#pragma once
#include "s25_stack.h"

/* The 0x405250 script engine always zeros its complete 32 KiB scratch
 * array before the zero-time wait at 0x40526d. Model only this exact
 * call. The guest prologue takes a signed remainder, hence a nonaligned
 * high address uses one extra 16-byte group in the prefix. */
enum { S28_BUF=0x8000u, S28_OFFSET=0x1ec6u, S28_RETURN=0x40526du };

static inline int s28_prepare(S25Plan *p,uint32_t sp,uint32_t base,uint32_t size,
                              uint32_t ctxt,uint32_t target,uint32_t value,
                              uint32_t len,uint32_t continuation)
{
    if(!base || size>UINT32_MAX-base || size<S28_OFFSET+S28_BUF ||
       !ctxt || ctxt<base || ctxt-base>size-(S28_OFFSET+S28_BUF) ||
       (sp&3u) || sp<S25_DEPTH || sp>UINT32_MAX-16u ||
       target!=ctxt+S28_OFFSET || value || len!=S28_BUF || continuation!=S28_RETURN)
        return 0;
    uint32_t lead=(0u-target)&15u;
    if(lead && target>=0x80000000u)lead+=16u;
    if(target<0x80000000u && target+lead>=0x80000000u)return 0;
    /* The guest array cannot alias the 68 bytes below the calling SP or
     * the return address/arguments. The host also checks native ranges. */
    if(target<sp+16u && sp-S25_DEPTH<target+len)return 0;
    p->sp=sp;p->dst=target;p->len=len;p->lead=lead;
    p->aligned=target+lead;p->body=(len-lead)&~127u;
    p->tail=(len-lead)&127u;p->inner_sp=sp-(lead?36u:0u);
    return 1;
}
