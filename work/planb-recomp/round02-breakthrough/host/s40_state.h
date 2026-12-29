#ifndef B04_S40_STATE_H
#define B04_S40_STATE_H
#include "s40_types.h"
/* Exact state BEFORE the retained ordinary iteration. The caller separately
   proves alias freedom and requires ordinary native 414730 semantics.
   Only stack[sp-4], stack[sp+0x10/14/18] may be represented. */
static inline int s40_predict(unsigned site, const S40Span *v, const S40State *in,
                              uint32_t frame, uint32_t retained, S40State *out)
{
    if (!out || !v || !in || site>1u || v->advance<3u || !in->si ||
        v->advance>UINT32_MAX-in->si || v->quote>1u ||
        v->last>255u || !v->last || retained>255u || !retained ||
        v->calls>v->advance || v->toggles>v->advance) return 0;
    S40State t=*in;
    t.si+=v->advance;
    if (!site) {
        if (in->slot10!=in->si || in->slot18!=in->b ||
            (in->b && in->b!=UINT32_MAX) || !frame || frame>UINT32_MAX-0x1e8cu ||
            v->index>512u || ((in->b!=0)^(v->toggles&1u))!=v->quote) return 0;
        t.b=v->quote?UINT32_MAX:0u;
        t.slot18=t.b;
        t.slot10=t.si;
        t.c=frame+0xe8cu+4u*v->index;
        t.a=v->quote?((v->index&~255u)|v->last):0u;
        if (v->calls) t.ret=0x00474ecbu;
    } else {
        if (in->slot10>1u || !in->b || v->advance>UINT32_MAX-in->b ||
            (in->slot10^(v->toggles&1u))!=v->quote || v->index) return 0;
        t.b+=v->advance;
        t.slot10=v->quote;
        t.slot14=t.si-1u;
        if (v->toggles) t.c=v->quote;
        t.a=(v->calls?0u:(in->a&~255u)) | retained;
        if (v->calls) t.ret=0x00475423u;
    }
    *out=t;
    return 1;
}
static inline int s40_equal(const S40State *a,const S40State *b) {
    return a->a==b->a && a->b==b->b && a->c==b->c && a->si==b->si &&
           a->slot10==b->slot10 && a->slot14==b->slot14 &&
           a->slot18==b->slot18 && a->ret==b->ret;
}
#endif
