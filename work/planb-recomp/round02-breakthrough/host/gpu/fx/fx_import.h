#pragma once
#include "fx_draw.h"

/* Import one pre-validated, still-borrowed T11Row. The caller must hold
 * T11's lease, have proved each pointer readable, and exclude aliasing with
 * the canvas or any writer. Private pool and batch must not overlap those
 * sources. All pointers are consumed before returning. Rejection poisons f.
 * x and count are pixels. a and b begin at the minimum sampled endpoint,
 * exactly like t11_source. Do not pass a pointer to an unvalidated guest VA. */
static inline bool fx_import_row(FxBuilder *f,unsigned k,unsigned y,GpuRow r,
                                 const uint8_t *a,const uint8_t *b,uint32_t words) {
    if (!fx_ready(f)) return false;
    if (!r.mode) return true;
    unsigned op=r.mode&255u;
    if (r.mode & ~511u) return fx_fail(f);
    if (op==ADD_SOLID || op==ZERO32 || (op>=FX_ADD_PAIR && op<=FX_CURVE_COLOR))
        return fx_row(f,k,y,r);
    bool filter=op==FX_FILTER || op==FX_FILTER_PAIR;
    uint32_t high=0;
    if (!a || !words || words>1032u || (filter!=(b!=NULL)) || op>FX_ADD_FULL ||
        !fx_extent(r.phase,r.step,r.count,&high) || high+(filter?1u:0u)>=words ||
        !fx_span(f->used,words*(filter?2u:1u),f->cap)) return fx_fail(f);
    r.base=f->used;
    memcpy(f->pool+f->used,a,words*4u);
    f->used+=words;
    if (filter) {
        r.aux=f->used;
        memcpy(f->pool+f->used,b,words*4u);
        f->used+=words;
    }
    return fx_row(f,k,y,r);
}

/* Unmasked 419210: one prepared, cropped group span. Use this before
 * t14_prepare_add discards the last group. CPU executes all guest effects.
 * Reject partial and masked rows. The caller must handle tails separately
 * or decline the enclosing draw; never skip a guest iteration. */
static inline bool fx_import_add(FxBuilder *f,unsigned k,unsigned y,
                                uint32_t x,uint32_t bytes,bool solid,bool page,
                                uint64_t colors,const uint8_t *source,uint32_t words,
                                uint32_t phase,uint32_t step) {
    unsigned block=page?32u:64u;
    if ((solid && page) || bytes<=block || bytes%block || bytes>GW*4u)
        return fx_fail(f);
    if (solid) return fx_solid(f,k,y,x,bytes/4u,FX_ADD_PAIR,(uint32_t)colors,
                               (uint32_t)(colors>>32),0);
    GpuRow r={FX_ADD_FULL,x,bytes/4u,0,0,page?phase:0u,page?step:65536u,0};
    return fx_import_row(f,k,y,r,source,NULL,words);
}

/* Mask consumed by 417AA6, already clipped to its output rectangle. Other
 * offset passes must be issued separately in the guest's original order. */
static inline bool fx_import_mask(FxBuilder *f,unsigned k,unsigned y,uint32_t x,
                                 uint32_t bgr,const uint8_t *mask,uint32_t n) {
    if (!fx_ready(f) || !mask || !n || n>GW || !fx_span(f->used,n,f->cap))
        return fx_fail(f);
    GpuRow r={FX_MASK_RGB,x,n,0,f->used,0,65536u,bgr};
    for(uint32_t i=0;i<n;++i) f->pool[f->used+i]=mask[i];
    f->used+=n;
    return fx_row(f,k,y,r);
}

/* Include after T11Draw is visible in the game's C translation unit. */
#ifdef B04_FX_IMPORT_T11
static inline bool fx_import_draw(FxBuilder *f,const T11Draw *d) {
    if (!fx_ready(f) || !d || !d->touched || !d->pixels) return fx_fail(f);
    unsigned k=f->batch->layers,touched=0,pixels=0;
    for (unsigned y=0;y<GH;++y) {
        const T11Row *r=&d->rows[y];
        if (!r->cmd.mode) continue;
        if (!fx_import_row(f,k,y,r->cmd,r->a,r->b,r->n)) return false;
        ++touched;
        pixels+=r->cmd.count;
    }
    if(touched!=d->touched || pixels!=d->pixels) return fx_fail(f);
    return true;
}
#endif
