#pragma once
#include <stdint.h>

/* Skip contiguous ordinary bytes, preserving one original iteration.
 * 475350 folds 0x10 to a newline. 47541a checks quotes and the original
 * line scanner. 474980 while quoted can still recognize '<PRE'. */
enum { S30_NORMAL=0, S30_LINE=1, S30_QUOTED=2, S30_N=3 };
static inline uint32_t s30_plain_count(unsigned kind,const uint8_t *src,uint32_t n)
{
    if(!src || kind>=S30_N || n<4u)return 0;
    uint32_t i=0;
    while(i+1u<n){
        unsigned c=src[i];
        if(!c)break;
        if(kind==S30_NORMAL){if(c==0x10u)break;}
        else if(kind==S30_LINE){
            if(c=='"' || c=='/' || c=='\r' || c=='\n')break;
        }else if(c=='"' || c=='<')break;
        ++i;
    }
    return i>=4u?i-1u:0;
}
