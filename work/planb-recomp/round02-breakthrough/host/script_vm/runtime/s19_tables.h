#pragma once
#include <stdint.h>
#include <string.h>
#include "t39_native_lookup.h"

/* A single current, validated, little-endian table mapping. Never retain
 * a record pointer or a negative result. The hash only filters candidates.
 * The scalar fallback looks through holes and DOES NOT test +4 (used).
 * The two array helpers below do test it, exactly as in their reference. */
static inline uint32_t s19_u32(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value,p,sizeof value);
    return value;
}

static int s19_lookup(const uint8_t *base,uint32_t va,uint32_t count,
                      const uint8_t *path,uint32_t len,T39NlResult *r)
{
    memset(r,0,sizeof *r);
    r->status=T39_NL_OK;
    for(uint32_t i=0;i<len;i++)r->hash+=path[i];
    for(uint32_t i=0;i<count;i++){
        const uint8_t *rec=base+(size_t)i*T39_NL_RECORD_STRIDE;
        if(s19_u32(rec+T39_NL_RECORD_HASH_OFFSET)!=r->hash)continue;
        r->hash_matches++;
        const uint8_t *key=rec+T39_NL_RECORD_PATH_OFFSET;
        const uint8_t *z=memchr(key,0,T39_NL_PATH_CAP);
        r->entries_scanned=i+1u;
        if(!z){r->status=T39_NL_ERR_PATH_LIMIT;return 0;}
        if(z-key==len && !memcmp(key,path,len)){
            r->record_index=i;
            r->record_va=va+i*T39_NL_RECORD_STRIDE;
            r->found=1;
            return 1;
        }
    }
    r->entries_scanned=count;
    return 0;
}

/* Same Count() semantics. A non-terminated name in ANY occupied slot
 * fails the entire read, even if it cannot match. No speculative copy.
 * Leave the exact-scalar fallback in the caller. */
static int s19_count(const uint8_t *table,uint32_t count,const char *path,
                     uint32_t len,uint32_t *out)
{
    uint32_t total=0;
    *out=0;
    for(uint32_t i=0;i<count;i++){
        const uint8_t *rec=table+(size_t)i*T39_NL_RECORD_STRIDE;
        if(!s19_u32(rec+4))continue;
        const uint8_t *name=rec+T39_NL_RECORD_PATH_OFFSET;
        const uint8_t *z=memchr(name,0,T39_NL_PATH_CAP);
        if(!z)return 0;
        size_t n=(size_t)(z-name);
        if(n<=len || name[len]!='/' || memcmp(name,path,len))continue;
        if(memchr(name+len+1,'/',n-len-1))continue;
        double d;
        memcpy(&d,rec+0x10,sizeof d);
        if(rec[0]!=0 || rec[0x98]!=0 || !(d==0.0))total++;
    }
    *out=total;
    return 1;
}
