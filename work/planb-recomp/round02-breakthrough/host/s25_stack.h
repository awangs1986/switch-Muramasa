#pragma once
#include <stdint.h>
#include <string.h>

/* Plan only the CRT zero-fill's SSE branch on the calling guest's own stack.
 * sp points to the pushed return address, followed by dst, value and size.
 * Never form a host pointer from an unchecked subtraction. Decline the
 * negative signed-address prologue, direction flag and every scratch alias.
 * The lifted outer routine uses a local ebp. Its native 4E6169 child leaves
 * the published frame at child_esp - 4, even after both local POPs. */
enum { S25_DEPTH = 68, S25_WORDS = 17, S25_LIMIT = 65536 };
typedef struct {
    uint32_t sp, dst, len, lead, aligned, body, tail, inner_sp;
} S25Plan;

static inline int s25_prepare(S25Plan *p, uint32_t base, uint32_t bytes,
                              uint32_t sp, uint32_t dst, uint32_t fill,
                              uint32_t len, uint32_t backwards, uint32_t sse)
{
    if (!base || bytes > UINT32_MAX-base || bytes < S25_DEPTH+16u ||
        (sp&3u) || sp-base < S25_DEPTH || sp-base > bytes-16u ||
        backwards || !sse || (fill&255u) || len < 256u || len > S25_LIMIT ||
        dst < sp+16u || dst >= 0x80000000u || len > bytes || dst-base > bytes-len)
        return 0;
    uint32_t lead=(0u-dst)&15u;
    uint32_t aligned=dst+lead;
    /* Non-aligned destinations recurse after the prefix. Avoid a signed
     * address transition even if the resulting pointer is 16-aligned. */
    if (aligned >= 0x80000000u) return 0;
    p->sp=sp; p->dst=dst; p->len=len; p->lead=lead;
    p->aligned=aligned;
    p->body=(len-lead)&~127u;
    p->tail=(len-lead)&127u;
    p->inner_sp=sp-(lead?36u:0u);
    return 1;
}

/* scratch[16] is [sp-4]. Preserve unmodified words. Do not write any lower
 * stack bytes that the lifted path left alone. All target words are aligned. */
static inline void s25_stack_effect(const S25Plan *p, uint32_t *scratch,
                                   uint32_t caller_bp, uint32_t caller_di)
{
    uint32_t *top=scratch+S25_WORDS;
    top[-1]=caller_bp;
    top[-2]=caller_di;
    if (p->lead) {
        top[-5]=p->lead;
        top[-6]=p->len-p->lead;
        top[-7]=0;
        top[-8]=p->aligned;
        top[-9]=0x004e6242u;
        top-=9;
        top[-1]=p->sp-4u;
        top[-2]=p->aligned;
    }
    top[-4]=p->tail;
    top[-6]=p->body;
    top[-7]=p->aligned;
    top[-8]=0x004e61f6u;
    if (p->tail) top[-3]=p->aligned+p->body;
}
