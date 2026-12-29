#pragma once
#include <stdint.h>

/* Stop at all bytes the original outer state machine or line/comment
 * scanner can distinguish. Also reserve one byte for lookahead and one
 * ordinary iteration for the real call/return, flags and register image. */
static inline uint32_t s29_include_prefix(const uint8_t *p,uint32_t bytes)
{
    if(!p || bytes<3u)return 0;
    uint32_t i=0;
    while(i+1u<bytes){
        uint8_t c=p[i];
        if(!c || c=='"' || c=='#' || c=='/' || c=='\r' || c=='\n')break;
        ++i;
    }
    return i>1u?i-1u:0u;
}

/* Keep ordered byte stores and re-read the original base at every
 * iteration. Leave the final store and exit condition to 0x472906.
 * A changed slot returns to the guest at exactly the first unwritten byte. */
static inline uint32_t s29_flags_prefix(const volatile uint32_t *slot,uint32_t expected,
                                         volatile uint8_t *out,uint32_t n,uint8_t value)
{
    if(!slot || !out || !expected || n<2u || value>1u)return 0;
    uint32_t i=0;
    while(i<n-1u && *slot==expected){
        out[i]=value;
        ++i;
    }
    return i;
}
static inline int s29_disjoint(uint32_t a,uint32_t na,uint32_t b,uint32_t nb)
{
    return na && nb && na<=UINT32_MAX-a && nb<=UINT32_MAX-b &&
           (a+na<=b || b+nb<=a);
}
