#include "t14_stream.h"
#include <stdio.h>
#include <stdlib.h>

static uint32_t state=0x4a3b1902u;
static uint32_t word(void)
{
    state^=state<<13;state^=state>>17;state^=state<<5;
    return state;
}
int main(void)
{
    const unsigned max=16u<<20;
    uint8_t *a=malloc(max+32u),*b=malloc(max+32u),*s=malloc(max+32u);
    if (!a || !b || !s) return 1;
    for (unsigned i=0;i<max+32u;++i) s[i]=(uint8_t)word();
    if (t14_stream_bytes(0,1,2,1) || t14_stream_bytes(1,1,2,1) ||
        t14_stream_bytes(2,16,143,1) || t14_stream_bytes(2,143,16,1) ||
        t14_stream_bytes(2,16,0,1) || t14_stream_bytes(2,UINT32_MAX-126u,0,0) ||
        t14_stream_bytes(2,1,UINT32_MAX-126u,1) ||
        t14_stream_bytes(max/64u+1u,1,0,0) || t14_stream_bytes(UINT32_MAX,1,0,0) ||
        t14_stream_bytes(2,16,144,1)!=128u || t14_stream_bytes(2,144,16,1)!=128u ||
        t14_stream_bytes(max/64u,128,0,0)!=max ||
        t14_stream_disjoint(a,a+127u,128u) || t14_stream_disjoint(a+127u,a,128u) ||
        t14_stream_disjoint(a,a,128u) || !t14_stream_disjoint(a,a+128u,128u) ||
        !t14_stream_disjoint(a+128u,a,128u)) return 2;
    unsigned long long total=0;
    for (unsigned t=0;t<4096u;++t) {
        unsigned n=t<3u?max:64u*(2u+word()%129u);
        unsigned d=word()%16u,o=word()%16u;
        uint64_t pattern=t%3u==0u?word()%256u*UINT64_C(0x0101010101010101):
            ((uint64_t)word()<<32u)|word();
        const uint8_t *src=t%3u==2u?s+o:NULL;
        memset(a,0xb3,n+32u);memset(b,0xb3,n+32u);
        for (unsigned i=0;i<n;i+=8u)
            memcpy(a+d+i,src?(const void*)(src+i):(const void*)&pattern,8u);
        t14_stream_write(b+d,src,n-64u,pattern);
        /* Original last group with 8 qword loads and 8 stores. */
        uint64_t live[8];
        for (unsigned k=0;k<8u;++k) {
            if (src) memcpy(live+k,src+n-64u+8u*k,8u);
            else live[k]=pattern;
        }
        memcpy(b+d+n-64u,live,64u);
        if (memcmp(a,b,n+32u)) return 3;
        total+=n;
    }
    free(s);free(a);free(b);
    printf("T14_STREAM_TEST cases=4096 bytes=%llu bounds=17 bad=0\n",total);
    return 0;
}
