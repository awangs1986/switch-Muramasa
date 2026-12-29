#pragma once
#include "fx_rows.h"

/* All dimensions are pixels. src points into already-frozen, disjoint storage.
 * A rejected draw must invalidate the entire candidate batch, not disappear. */
typedef struct {
    uint32_t base, width, height, pitch;
} FxImage;

typedef struct {
    Batch *batch;
    uint32_t *pool;
    uint32_t cap,used;
    bool failed;
} FxBuilder;

static inline bool fx_fail(FxBuilder *f) {
    if (f) f->failed=true;
    return false;
}
static inline bool fx_ready(const FxBuilder *f) {
    return f && f->batch && f->pool && !f->failed && f->used<=f->cap && f->cap<=FX_WORDS;
}
static inline bool fx_bounds(FxBuilder *f,FxImage s) {
    if (!fx_ready(f) || !s.width || !s.height || s.width>s.pitch ||
        (uint64_t)s.pitch*s.height>f->used || !fx_span(s.base,s.pitch*s.height,f->used))
        return fx_fail(f);
    return true;
}
static inline bool fx_seal(const FxBuilder *f) {
    return fx_ready(f) && fx_validate(f->batch,f->pool,f->used);
}
static inline bool fx_row(FxBuilder *f,unsigned k,unsigned y,GpuRow r) {
    if (!fx_ready(f) || !fx_emit(f->batch,k,y,r,f->pool,f->used)) return fx_fail(f);
    return true;
}
static inline bool fx_transform(FxBuilder *f,unsigned k,unsigned y,GpuRow r,
                                FxImage s,uint32_t q,uint32_t delta_q) {
    if (!fx_bounds(f,s)) return false;
    r.base=s.base;
    if (!fx_axis(f->batch,k,y,r,f->pool,f->cap,&f->used,s.width,s.height,s.pitch,q,delta_q))
        return fx_fail(f);
    return true;
}
/* Caller supplies the original displacement offsets, including any edge rules. */
static inline bool fx_displace(FxBuilder *f,unsigned k,unsigned y,GpuRow r,
                               FxImage s,const uint32_t *offsets) {
    if (!fx_bounds(f,s) || !offsets || !r.count || r.count>GW) return fx_fail(f);
    for (unsigned i=0;i<r.count;++i)
        if (offsets[i]>=s.pitch*s.height || offsets[i]%s.pitch>=s.width) return fx_fail(f);
    r.base=s.base;
    if (!fx_warp(f->batch,k,y,r,f->pool,f->cap,&f->used,s.pitch*s.height,offsets))
        return fx_fail(f);
    return true;
}
/* A layer of an already-clipped sprite, particle, historical canvas or mask.
 * A mask word holds the stage's exact 8-bit factor in its low byte.
 * For 417AA6 src is the mask itself, arg is the packed solid BGR.
 * For MASK_LERP arg is a second full-resolution factor-plane offset.
 * No implicit clipping: it would change the origin of paired alpha tests. */
static inline bool fx_sprite(FxBuilder *f,unsigned k,uint32_t x,uint32_t y,
                             FxImage src,uint32_t mode,uint32_t factor,uint32_t arg) {
    if (!fx_bounds(f,src) || x>=GW || y>=GH || src.width>GW-x || src.height>GH-y ||
        (mode&~511u)) return fx_fail(f);
    uint32_t op=mode&255u;
    if (!(op==ADD || op==CURVE || op==LERP || op==TINT || op==PAIR421 || op==COPY32 ||
          op==FX_ADD_FULL || op==FX_MASK_RGB || op==FX_MASK_LERP)) return fx_fail(f);
    if (op==FX_MASK_LERP && !fx_span(arg,src.width*src.height,f->used)) return fx_fail(f);
    for (unsigned j=0;j<src.height;j++) {
        GpuRow r={mode,x,src.width,factor,src.base+j*src.pitch,0,65536u,
                  op==FX_MASK_LERP?arg+j*src.width:arg};
        if (!fx_row(f,k,y+j,r)) return false;
    }
    return true;
}
static inline bool fx_solid(FxBuilder *f,unsigned k,unsigned y,unsigned x,unsigned count,
                            uint32_t op,uint32_t color0,uint32_t color1,uint32_t factor) {
    if (op!=ADD_SOLID && op!=ZERO32 && (op<FX_ADD_PAIR || op>FX_CURVE_COLOR)) return fx_fail(f);
    GpuRow r={op,x,count,factor,color0,0,0,color1};
    return fx_row(f,k,y,r);
}
