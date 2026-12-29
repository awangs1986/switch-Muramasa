#pragma once
#include "../blend_rows.h"

/* Isolated ABI extension, NOT valid input for T15's stock shader/slot allocator.
 * All source addresses are word indices into a sealed private atlas. */
enum {
    FX_FILTER=9, FX_FILTER_PAIR=10, FX_ADD_FULL=11, FX_ADD_PAIR=12,
    FX_FADE_PAIR=13, FX_TINT_PAIR=14, FX_FILL_PAIR=15, FX_CURVE_COLOR=16,
    FX_MASK_RGB=17, FX_MASK_LERP=18, FX_AFFINE=512, FX_REMAP=1024,
    FX_WORDS=8*GW*GH
};
static inline bool fx_span(uint32_t base,uint32_t n,uint32_t words) {
    return base<=words && n<=words-base;
}
static inline bool fx_extent(uint32_t phase,uint32_t step,uint32_t count,uint32_t *hi) {
    int64_t delta=step<=INT32_MAX ? (int64_t)step : (int64_t)step-4294967296LL;
    if (!count || count>GW) return false;
    int64_t end=(int64_t)phase+delta*(count-1u);
    if (end<0 || end>UINT32_MAX) return false;
    *hi=(phase>(uint32_t)end ? phase : (uint32_t)end)>>16;
    return true;
}
static inline bool fx_row_ok(GpuRow r,const uint32_t *pool,uint32_t words) {
    if (words>FX_WORDS || (words && !pool)) return false;
    if (!r.mode) return true;
    uint32_t op=r.mode&255u;
    bool affine=(r.mode&FX_AFFINE)!=0,remap=(r.mode&FX_REMAP)!=0;
    bool filter=op==FX_FILTER || op==FX_FILTER_PAIR;
    if (!op || op>FX_MASK_LERP || (r.mode&~2047u) || (affine && remap) ||
        ((r.mode&USE_ALPHA) && op>TINT) || r.x>=GW || !r.count ||
        r.count>GW-r.x || r.factor>255u) return false;
    if (op==ADD_SOLID || op==ZERO32 || (op>=FX_ADD_PAIR && op<=FX_CURVE_COLOR))
        return !affine && !remap;
    if ((op==FX_MASK_RGB || op==FX_MASK_LERP) && (affine || remap)) return false;
    if (remap) {
        // Descriptor [source words, pixelOffset0,...] for non-linear displacement.
        if (filter || !fx_span(r.aux,r.count+1u,words)) return false;
        uint32_t n=pool[r.aux];
        if (!fx_span(r.base,n,words)) return false;
        for (uint32_t i=0;i<r.count;i++)
            if (pool[r.aux+1u+i]>=n) return false;
        return true;
    }
    uint32_t hi=0;
    if (!fx_extent(r.phase,r.step,r.count,&hi)) return false;
    if (affine) {
        // [pitchWords,Q,S,width,height], fastest row coordinate P, R in cmd.
        if (!fx_span(r.aux,5u,words)) return false;
        const uint32_t *a=pool+r.aux;
        uint32_t hy=0;
        if (!fx_extent(a[1],a[2],r.count,&hy) || a[3]>a[0] ||
            hi+(filter?1u:0u)>=a[3] || hy+(filter?1u:0u)>=a[4]) return false;
        return (uint64_t)a[0]*a[4]<=words && fx_span(r.base,a[0]*a[4],words);
    }
    if (!fx_span(r.base,hi+(filter?2u:1u),words)) return false;
    if (filter) return fx_span(r.aux,hi+2u,words);
    if (op==FX_MASK_LERP) return fx_span(r.aux,r.count,words);
    return true;
}
static inline bool fx_validate(const Batch *b,const uint32_t *pool,uint32_t words) {
    if (!b || !b->layers || b->layers>MAX_LAYERS || words>FX_WORDS || (words && !pool))
        return false;
    for (unsigned k=0;k<b->layers;k++)
        for (unsigned y=0;y<GH;y++)
            if (!fx_row_ok(b->row[k][y],pool,words)) return false;
    return true;
}

/* Builder borrows only private snapshots. Producer provides already clipped
 * row spans, original fixed point coordinates and original compositing order.
 * Empty layers cannot be added accidentally by skipping a layer number. */
static inline bool fx_emit(Batch *b,unsigned k,unsigned y,GpuRow r,
                           const uint32_t *pool,uint32_t words) {
    if (!b || k>=MAX_LAYERS || y>=GH || k>b->layers || k+1u<b->layers ||
        !r.mode || b->row[k][y].mode || !fx_row_ok(r,pool,words)) return false;
    b->row[k][y]=r;
    b->layers=k+1u;
    return true;
}
static inline bool fx_axis(Batch *b,unsigned layer,unsigned y,GpuRow r,
                           uint32_t *pool,uint32_t cap,uint32_t *used,
                           uint32_t width,uint32_t height,uint32_t pitch,uint32_t q,uint32_t s) {
    if (!pool || !used || cap>FX_WORDS || !fx_span(*used,5u,cap) ||
        (uint64_t)height*pitch>*used || !fx_span(r.base,height*pitch,*used)) return false;
    uint32_t desc[5]={pitch,q,s,width,height};
    r.mode|=FX_AFFINE;
    r.aux=*used;
    memcpy(pool+*used,desc,sizeof(desc));
    if (!fx_emit(b,layer,y,r,pool,*used+5u)) return false;
    *used+=5u;
    return true;
}
static inline bool fx_warp(Batch *b,unsigned layer,unsigned y,GpuRow r,
                           uint32_t *pool,uint32_t cap,uint32_t *used,
                           uint32_t source_words,const uint32_t *offsets) {
    if (!pool || !used || !offsets || !r.count || r.count>GW || cap>FX_WORDS ||
        !fx_span(*used,1u+r.count,cap) || !fx_span(r.base,source_words,*used)) return false;
    r.mode|=FX_REMAP;
    r.aux=*used;
    memmove(pool+*used+1u,offsets,r.count*sizeof(uint32_t));
    pool[*used]=source_words;
    if (!fx_emit(b,layer,y,r,pool,*used+r.count+1u)) return false;
    *used+=1u+r.count;
    return true;
}
