/* Deterministic x86 loop transcription vs. bounded search. No locale,
 * operating system, file system or game dependency. */
#include "t14_text.h"
#include <stdio.h>
#include <stdlib.h>

static uint32_t random_state=0x17e4812u;
static uint32_t take(void)
{
    random_state=random_state*1664525u+1013904223u;
    return random_state>>8u;
}
static T14Search literal(const uint8_t *h,uint32_t n,const uint8_t *s,uint32_t m,
                         const uint8_t *classes,uint32_t key,uint32_t locale,uint32_t out_edx)
{
    T14Search r={0};
    unsigned i=0,j=0;
    for (;;) {
        if (i>n-m) break;
        r.last=h[i];
        out_edx=(out_edx&0xffffff00u)|h[i];
        j=0;
        if (h[i]) {
            do {
                out_edx=(out_edx&0xffffff00u)|s[j];
                if (!s[j] || h[i+j]!=s[j]) break;
                ++j;
            } while (h[i+j]);
        }
        if (!s[j]) {
            r.out_ecx=key+j; r.out_edx=out_edx; r.found=1; break;
        }
        r.out_ecx=classes[h[i]]&4u;
        r.out_edx=out_edx=locale;
        ++i;
        if (r.out_ecx) {
            if (!h[i]) break;
            ++i;
        }
        if (!h[i]) break;
    }
    r.delta=i;
    return r;
}
int main(void)
{
    uint8_t h[129],s[20],classes[256],name[16];
    unsigned hit=0,tail=0,lastlead=0,prefix=0;
    for (unsigned trial=0;trial<100000u;++trial) {
        unsigned n=1+take()%128u, limit=n<19u?n:19u, m=1+take()%limit;
        uint32_t key=take(),locale=take(),dl=take();
        for (unsigned i=0;i<256u;++i)
            classes[i]=trial%3u==0u?(uint8_t)take():(uint8_t)((i>=0x81u && i<0xffu)?4u:0);
        for (unsigned i=0;i<n;++i) h[i]=(uint8_t)(1u+take()%255u);
        for (unsigned i=0;i<m;++i) s[i]=(uint8_t)(1u+take()%255u);
        if (trial%4u==0u) memcpy(s,h+n-m,m);
        if (trial%4u==1u) memcpy(s,h+take()%(n-m+1u),m);
        if (trial%4u==2u) memcpy(s,h,m);
        h[n]=s[m]=0;
        T14Search a=literal(h,n,s,m,classes,key,locale,dl);
        T14Search b=t14_search_bytes(h,n,s,m,classes,key,locale,dl);
        if (a.found!=b.found || a.out_ecx!=b.out_ecx || a.out_edx!=b.out_edx || a.last!=b.last || a.delta!=b.delta) {
            printf("mismatch trial=%u n=%u m=%u\n",trial,n,m);return 1;
        }
        hit+=b.found;
        tail+=b.found && b.delta+m==n;
        lastlead+=!b.found && b.delta==n && b.out_ecx==4u;
        for (unsigned i=0;i<16u;++i) name[i]=(uint8_t)take();
        unsigned zero=take()%18u;
        if (zero<16u) name[zero]=0;
        int pred=name[0] && name[0]!=s[0] && memchr(name,0,16)!=NULL;
        if (t14_mismatch16(name,s[0])!=pred) return 2;
        prefix+=pred;
    }
    printf("T14_TEXT_TEST cases=100000 hit=%u tail=%u trailing_lead=%u prefix=%u bad=0\n",
           hit,tail,lastlead,prefix);
    return !hit || !tail || !lastlead || !prefix;
}
