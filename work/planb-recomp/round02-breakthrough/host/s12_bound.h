#pragma once
#include <stdint.h>
#include <string.h>

/* Not a cached length. The hint is merely a place to look for a zero
 * inside this call's validated readable mapping. There is no host pointer,
 * no retained allocation identity and no assumption that bytes stay equal
 * across calls. All checks precede dereferencing the proposed position. */
#define S12_SLOTS 8u
typedef struct { uint32_t end,zero; } S12Hint;
typedef struct { S12Hint hint[S12_SLOTS]; unsigned next; } S12Bounds;

static void s12_remember(S12Bounds *b,uint32_t va,uint32_t avail,uint32_t off)
{
    if(avail<2u || va>UINT32_MAX-avail || off>avail-2u)return;
    unsigned slot=b->next++&(S12_SLOTS-1u);
    b->hint[slot].end=va+avail;
    b->hint[slot].zero=va+off;
}

/* A witness allows the caller to use a conservative upper bound for
 * lexical reads. It must NOT be used as a string length, hash key or
 * copy size. Ordinary walking still tests every visited byte for zero. */
static uint32_t s12_find(const S12Bounds *b,const uint8_t *src,uint32_t va,uint32_t avail)
{
    if(avail<2u || va>UINT32_MAX-avail)return 0;
    for(unsigned i=0;i<S12_SLOTS;i++){
        const S12Hint *h=&b->hint[(b->next-1u-i)&(S12_SLOTS-1u)];
        if(h->end!=va+avail || h->zero<va)continue;
        uint32_t off=h->zero-va;
        if(off<=avail-2u && src[off]==0)return off+2u;
    }
    return 0;
}

/* 414730 can jump beyond a terminator (notably a trailing // comment).
 * Tighten to the first NUL in the skipped range before the original
 * post-call bounds check. A jump to a NUL is caught by that check's
 * normal live byte read. Never read beyond the established mapping. */
static uint32_t s12_jump(const uint8_t *src,uint32_t bound,uint32_t from,uint32_t to)
{
    if(from>=bound || to<=from)return bound;
    if(to>bound)to=bound;
    const uint8_t *z=(const uint8_t*)memchr(src+from,0,to-from);
    if(!z)return bound;
    uint32_t at=(uint32_t)(z-src);
    return at<bound-1u?at+2u:bound;
}
