/* The guest performs a byte substring comparison, advancing each new
 * candidate by a whole multibyte character using its live classification
 * table (not the host locale). Lengths exclude each terminating NUL.
 * Preserve the registers and the byte at EBP-1 as seen by the two
 * original continuations, including a match at the very end of a string.
 * The caller has already checked both terminators, lengths and disjoint
 * scratch memory. No read may exceed one of the three provided ranges. */
#pragma once
#include <stdint.h>
#include <string.h>
typedef struct { uint32_t delta,out_ecx,out_edx; uint8_t last,found; } T14Search;
static T14Search t14_search_bytes(const uint8_t *h,uint32_t n,const uint8_t *s,
                                 uint32_t m,const uint8_t *classes,
                                 uint32_t needle,uint32_t locale,uint32_t out_edx)
{
    T14Search r={0};
    uint32_t i=0;
    while (i<=n-m) {
        uint8_t c=h[i];
        r.last=c;
        if (c==s[0] && (m==1u || !memcmp(h+i+1u,s+1u,m-1u))) {
            r.found=1;
            r.out_ecx=needle+m;
            /* A hit at haystack NUL exits at 4E with the LAST needle
             * byte still in DL. Earlier matches read needle NUL at 3D. */
            r.out_edx=(out_edx&0xffffff00u)|(i+m==n?s[m-1u]:0u);
            break;
        }
        r.out_ecx=classes[c]&4u;
        r.out_edx=out_edx=locale;
        i+=1u+(r.out_ecx && i+1u<n);
    }
    r.delta=i;
    return r;
}

/* An exact first-byte rejection is useful for long NSS lists. Retain
 * the old overflow behaviour for names without a nearby NUL. Only
 * inspect bytes from a validated node. No unaligned word dereference. */
static int t14_mismatch16(const uint8_t *s,uint8_t key)
{
    if (!s[0] || s[0]==key) return 0;
    const uint64_t ones=UINT64_C(0x0101010101010101);
    const uint64_t high=UINT64_C(0x8080808080808080);
    uint64_t a,b;
    memcpy(&a,s,8);
    memcpy(&b,s+8,8);
    return ((((a-ones)&~a)|((b-ones)&~b))&high)!=0;
}
