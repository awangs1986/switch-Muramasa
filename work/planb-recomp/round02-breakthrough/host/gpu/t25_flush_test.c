/* Win64 or devkit host test. No GPU or copyrighted assets needed. */
#include <stdio.h>
#include "t25_flush.h"
static uint32_t seed = 123u;
static uint32_t rnd(void){ seed = seed * 1664525u + 1013904223u; return seed; }
int main(void) {
    unsigned runs=0,split=0;
    for (unsigned round=0;round<20000u;round++) {
        uint32_t lo=UINT32_MAX, hi=0, pos[576], len[576], n=0;
        T25Flush p={0};
        uint32_t stride=1024, slot=(round%12u)*stride*576u;
        for (uint32_t y=0;y<576;y++) {
            if (round%3u==0u && y>29u && y<491u) continue;
            if (round%3u==1u && (rnd()>>28)!=0u) continue;
            uint32_t at=slot+y*stride;
            uint32_t size=1u+(rnd()>>22);
            pos[n]=at; len[n++]=size;
            if (at<lo) lo=at;
            if (at+size>hi) hi=at+size;
            t25_flush_add(&p,at,at+size);
        }
        if (!n) continue;
        ++runs;
        int two=t25_flush_split(&p,lo,hi);
        split+=two;
        if (round%3u==2u && two) return 1;
        if (round%3u==0u && !two) return 2;
        for(uint32_t i=0;i<n;i++) {
            if(pos[i]<lo || pos[i]+len[i]>hi) return 3;
            if(two && pos[i]+len[i]>p.gap_start && pos[i]<p.gap_end) return 4;
        }
    }
    printf("T25 flush cases=%u split=%u missed=0 max_calls=2\n",runs,split);
    return split && runs==20000u ? 0 : 5;
}
