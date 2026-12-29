#pragma once
#include <stdint.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
/* The exact first zero within the already validated live mapping. No
 * cross-call state. Only read complete groups that fit, and let the CRT
 * resolve the first position within a matching group and the short tail. */
static const uint8_t *s11_zero(const uint8_t *p,uint32_t len)
{
    while(len>=64u){
#ifdef __aarch64__
        uint8x16_t a=vminq_u8(vld1q_u8(p),vld1q_u8(p+16));
        uint8x16_t b=vminq_u8(vld1q_u8(p+32),vld1q_u8(p+48));
        if(vminvq_u8(vminq_u8(a,b))==0u)
            return (const uint8_t*)memchr(p,0,64u);
#else
        const uint8_t *z=(const uint8_t*)memchr(p,0,64u);
        if(z)return z;
#endif
        p+=64u;
        len-=64u;
    }
    return len?(const uint8_t*)memchr(p,0,len):NULL;
}
