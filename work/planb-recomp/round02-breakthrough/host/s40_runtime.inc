/* Include immediately after host/s30_plain.inc.  No input, scheduling,
   display, event, or public object write belongs in this module. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
#include "s40_state.h"
#include "s40_apply.h"
#include "s40_key.h"

unsigned b04_s40_mode;
typedef struct {
    uint64_t tried, taken, checked, bytes, calls, toggles, nonempty;
    uint32_t active, bad, sp, frame, previous;
    S40State predicted;
} S40Check;

static S40Check s40_checks[2];
#define S40_ADD(f,v) __atomic_fetch_add(&(f),(v),__ATOMIC_RELAXED)
#define S40_RD(f) __atomic_load_n(&(f),__ATOMIC_ACQUIRE)
#define S40_SET(f,v) __atomic_store_n(&(f),(v),__ATOMIC_RELEASE)

static void s40_start(void)
{
    unsigned m=t14_switch_mode("sdmc:/muramasa/b04-s40.txt",NULL);
    b04_s40_mode=0;
    if(!m)return;
    if(m>2u || b04_s30_mode || s36_owner_enabled()){
        b04_sw_evidence("S40_DISABLED incompatible profile");
        return;
    }
#ifndef B04_S40_EXPERIMENTAL
    if(m==1u){
        b04_sw_evidence("S40_DISABLED build is verify-only");
        return;
    }
#endif
    b04_s40_mode=m;
}

/* The owner is tid 3; the shutdown reporter only reads atomic counters.
   Fail closed if a checkpoint is crossed or the stack frame changes. */
static void s40_bad(S40Check *v)
{
    S40_ADD(v->bad,1u);
    S40_SET(v->active,0u);
}
static S40State s40_read_state(uint32_t sp)
{
    S40State t;
    t.a=g_eax; t.b=g_ebx; t.c=g_ecx; t.si=g_esi;
    t.slot10=b04_read32(sp+0x10u); t.slot14=b04_read32(sp+0x14u);
    t.slot18=b04_read32(sp+0x18u); t.ret=b04_read32(sp-4u);
    return t;
}

void b04_s40_step(unsigned site,uint32_t frame,uint32_t sp)
{
    const unsigned mode=b04_s40_mode;
    if(!mode || site>1u || b04_thread_id!=3)return;
    S40Check *v=s40_checks+site;
    if(S40_RD(v->bad))return;
    /* S7 may consume an unquoted run in one iteration. Start new
       predictions only in quoted text. Always observe pending endpoints. */
    if(!site && !g_ebx && !S40_RD(v->active))return;
    if(g_insn_pc!=(site?0x4753f4u:0x474980u) || !b04_native_leaves_enabled ||
       !frame || sp<4u || sp!=g_esp || !s29_guard(sp-4u,0x24u)){
        if(S40_RD(v->active))s40_bad(v);
        return;
    }
    uint32_t addr=g_esi;
    if(S40_RD(v->active)){
        if(sp!=v->sp || frame!=v->frame || addr<=v->previous || addr>v->predicted.si){
            s40_bad(v);return;
        }
        v->previous=addr;
        if(addr==v->predicted.si){
            S40State actual=s40_read_state(sp);
            if(!s40_equal(&actual,&v->predicted)){s40_bad(v);return;}
            S40_ADD(v->checked,1u);
            S40_SET(v->active,0u);
        }
        return;
    }

    if(!addr)return;
    S40_ADD(v->tried,1u);
    uint32_t n=b04_blit_avail(addr);
    if(n>32768u)n=32768u;
    if(n<4u || n>UINT32_MAX-addr)return;
    const uint8_t *src=s29_span(addr,n,0);
    if(!src)return;
    S40State before=s40_read_state(sp), after;
    if(before.si!=addr)return;
    S40Span run;
    if(!site){
        if(frame>UINT32_MAX-0x1e8cu || before.slot10!=addr ||
           before.slot18!=before.b || (before.b && before.b!=UINT32_MAX))return;
        const uint8_t *obj=s29_span(frame,0x1e8cu,0);
        if(!obj || s9_alias(src,n,obj,0x1e8cu) ||
           t14_heap_known(frame+0xe8cu,0x1000u)!=obj+0xe8cu)return;
        uint32_t end;
        memcpy(&end,obj+0xdf8u,sizeof(end));
        if(end<=4u || end-4u<=addr)return;
        run=s40_apply(src,n,addr,end-4u,before.b!=0,obj+0xe8cu,2048u);
        /* An unquoted tail can contain a checkpoint skipped by S7.
           Rewind to just before its closing quote, leaving that original
           iteration (or another quoted byte) to the lifted engine. */
        while(run.advance && !run.quote){
            uint8_t c=src[--run.advance];
            --run.calls;
            if(c=='"'){run.quote=1u;--run.toggles;}
        }
        if(run.advance<3u)return;
        run.last=src[run.advance-1u];
    }else{
        if(before.slot10>1u || !before.b)return;
        run=s40_key(src,n,before.slot10);
        if(run.advance){
            if(before.b>UINT32_MAX-run.advance)return;
            /* No mask byte is written for this plain prefix. Verify the
               full advanced range, including the retained original byte. */
            const uint8_t *flags=s29_span(before.b,run.advance+1u,1);
            if(!flags || s9_alias(src,n,flags,run.advance+1u))return;
        }
    }
    if(!run.advance || run.advance>=n ||
       !s40_predict(site,&run,&before,frame,src[run.advance],&after))return;
    S40_ADD(v->taken,1u);
    S40_ADD(v->bytes,run.advance);
    S40_ADD(v->calls,run.calls);
    S40_ADD(v->toggles,run.toggles);
    if(run.index)S40_ADD(v->nonempty,1u);
    if(mode==2u){
        v->predicted=after;
        v->sp=sp; v->frame=frame; v->previous=addr;
        S40_SET(v->active,1u);
        return;
    }
#ifdef B04_S40_EXPERIMENTAL
    /* Only thread-private final state. The original loop executes at
       least its last ordinary iteration, then all control operations. */
    if(run.calls)b04_write32(sp-4u,after.ret);
    if(!site){
        if(run.toggles)b04_write32(sp+0x18u,after.slot18);
        b04_write32(sp+0x10u,after.slot10);
    }else{
        if(run.toggles)b04_write32(sp+0x10u,after.slot10);
        b04_write32(sp+0x14u,after.slot14);
    }
    g_eax=after.a;g_ebx=after.b;g_ecx=after.c;g_esi=after.si;
#endif
}

static void s40_finish(void)
{
    if(!b04_s40_mode)return;
    for(unsigned i=0;i<2u;++i){
        const S40Check *v=s40_checks+i;
        char line[280];
        snprintf(line,sizeof line,
           "S40_SITE%u mode=%u tried=%llu taken=%llu checked=%llu bytes=%llu calls=%llu toggles=%llu nonempty=%llu bad=%u active=%u",
           i,b04_s40_mode,(unsigned long long)S40_RD(v->tried),
           (unsigned long long)S40_RD(v->taken),(unsigned long long)S40_RD(v->checked),
           (unsigned long long)S40_RD(v->bytes),(unsigned long long)S40_RD(v->calls),
           (unsigned long long)S40_RD(v->toggles),(unsigned long long)S40_RD(v->nonempty),
           S40_RD(v->bad),S40_RD(v->active));
        b04_sw_evidence(line);
    }
}
#undef S40_RD
#undef S40_ADD
#undef S40_SET
#endif
