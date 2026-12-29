/* The guest copies eight qwords to eight disjoint output qwords or
 * repeats one pattern. Only complete non-overlapping spans are eligible.
 * All size and range checks must finish before the first write. */
#pragma once
#include <stdint.h>
#include <string.h>

static uint32_t t14_stream_bytes(uint32_t groups,uint32_t dst,uint32_t src,int copy)
{
    if (groups<2u || groups>(16u<<20)/64u) return 0;
    uint32_t n=groups*64u;
    if (!dst || n>UINT32_MAX-dst) return 0;
    if (copy && (!src || n>UINT32_MAX-src || (src<dst+n && dst<src+n))) return 0;
    return n;
}

static int t14_stream_disjoint(const uint8_t *a,const uint8_t *b,size_t n)
{
    uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    return a && b && (x<y?y-x:x-y)>=n;
}

/* memcpy is legal only after both guest and host disjointness checks.
 * Fill the exact eight-byte pattern, even when it isn't a single color.
 * Each unrolled block is independently in bounds, with no rounded tail. */
static void t14_stream_write(uint8_t *out,const uint8_t *src,uint32_t n,uint64_t value)
{
    if (src) {
        memcpy(out,src,n);
    } else if ((uint64_t)(uint8_t)value*UINT64_C(0x0101010101010101)==value) {
        memset(out,(uint8_t)value,n);
    } else {
        uint64_t tile[8]={value,value,value,value,value,value,value,value};
        for (uint32_t i=0;i<n;i+=64u) memcpy(out+i,tile,64u);
    }
}
