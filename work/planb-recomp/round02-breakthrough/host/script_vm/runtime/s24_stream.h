#pragma once
#include "s19_tables.h"

/* Caller proved the entire mapping with s19_span and checked the input.
 * Prefetches cannot escape it. No persistent key, hash or address cache.
 * The scalar meaning of used==0 is deliberately different from Count(). */
static inline int s24_check_key(const uint8_t *rec,uint32_t i,uint32_t va,
                               const uint8_t *key,uint32_t len,T39NlResult *r)
{
    ++r->hash_matches;
    const uint8_t *p=rec+T39_NL_RECORD_PATH_OFFSET;
    const uint8_t *z=(const uint8_t *)memchr(p,0,T39_NL_PATH_CAP);
    r->entries_scanned=i+1u;
    if(!z){r->status=T39_NL_ERR_PATH_LIMIT;return 1;}
    if((size_t)(z-p)!=len || memcmp(p,key,len))return 0;
    r->found=1;
    r->record_index=i;
    r->record_va=va+i*T39_NL_RECORD_STRIDE;
    return 1;
}

static inline int s24_probe_one(const uint8_t *rec,uint32_t i,uint32_t va,
                               const uint8_t *key,uint32_t len,T39NlResult *r)
{
    return s19_u32(rec+T39_NL_RECORD_HASH_OFFSET)==r->hash &&
           s24_check_key(rec,i,va,key,len,r);
}

static inline void s24_hint(const uint8_t *rec)
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(rec+T39_NL_RECORD_HASH_OFFSET,0,0);
#else
    (void)rec;
#endif
}

static int s24_stream_lookup(const uint8_t *base,uint32_t va,uint32_t count,
                             const uint8_t *key,uint32_t len,T39NlResult *r)
{
    const size_t step=T39_NL_RECORD_STRIDE;
    uint32_t i=0;
    memset(r,0,sizeof *r);
    r->status=T39_NL_OK;
    for(uint32_t j=0;j<len;++j)r->hash+=key[j];
    for(;count-i>=4u;i+=4u){
        const uint8_t *p=base+(size_t)i*step;
        if(count-i>=12u){
            s24_hint(p+8u*step);
            s24_hint(p+9u*step);
            s24_hint(p+10u*step);
            s24_hint(p+11u*step);
        }
        /* Only hints look ahead. Short-circuit before a later logical read. */
        if(s24_probe_one(p,i,va,key,len,r) ||
           s24_probe_one(p+step,i+1u,va,key,len,r) ||
           s24_probe_one(p+2u*step,i+2u,va,key,len,r) ||
           s24_probe_one(p+3u*step,i+3u,va,key,len,r))return r->found!=0;
    }
    for(;i<count;++i){
        if(s24_probe_one(base+(size_t)i*step,i,va,key,len,r))return r->found!=0;
    }
    r->entries_scanned=count;
    return 0;
}

static inline int s24_same(const T39NlResult *a,const T39NlResult *b)
{
    return a->status==b->status && a->found==b->found &&
           a->record_va==b->record_va && a->record_index==b->record_index &&
           a->hash==b->hash && a->entries_scanned==b->entries_scanned &&
           a->hash_matches==b->hash_matches;
}
