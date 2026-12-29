// Desktop oracle. The math functions in reference.inc are extracted verbatim
// from b04_probe.c and t14_add_native.inc (T15 57fd28c), not from GLSL.
static U fetch(const GpuRow &r, const U *p, U i) {
    U op=r.mode&255u;
    if (op==FX_CURVE_COLOR) return r.base;
    if (op==ADD_SOLID || op==FX_FILL_PAIR || op==FX_TINT_PAIR)
        return ((i & 1u) && i < r.count/16*16) ? r.aux : r.base;
    if (op==FX_FADE_PAIR || op==FX_ADD_PAIR) return i%2 ? r.aux : r.base;
    if (r.mode&FX_REMAP) return p[r.base+p[r.aux+1+i]];
    U coord=r.phase+i*r.step;
    U col=coord/65536, top=r.base+col, bottom=r.aux+col, fy=r.factor;
    if (r.mode&FX_AFFINE) {
        const U *a=p+r.aux;
        U v=U(int64_t(a[1])+int64_t(int32_t(a[2]))*i);
        top+=a[0]*(v/65536);
        bottom=top+a[0];
        fy=(v/256)%256;
    }
    if (op==FX_FILTER || op==FX_FILTER_PAIR)
        return b04_b422_bilerp(p[top],p[top+1],p[bottom],p[bottom+1],(coord/256)%256,fy);
    return p[top];
}

static void cpu(const Batch &b,const U *p,U *out) {
    for(U layer=0;layer<b.layers;++layer) for(U y=0;y<H;++y) {
        const auto &r=b.row[layer][y];
        if (!r.mode) continue;
        U *dst=out+y*W+r.x;
        U op=r.mode&255;
        if (op==ZERO32) { memset(dst,0,r.count*4); continue; }
        if (op==FX_ADD_PAIR || (op==FX_ADD_FULL && !(r.mode&(FX_AFFINE|FX_REMAP)))) {
            U kind=op==FX_ADD_PAIR?T14_SOLID:
                (r.step==65536u && !r.phase?T14_LINEAR:T14_PAGE);
            const uint8_t *src=op==FX_ADD_PAIR?nullptr:(const uint8_t*)(p+r.base);
            t14_add_span((uint8_t*)dst,src,r.count*4,kind,r.phase,r.step,
                         r.base|(uint64_t(r.aux)<<32));
            continue;
        }
        for(U i=0;i<r.count;++i) {
            U &d=dst[i],s=fetch(r,p,i);
            U f=(r.mode&USE_ALPHA)?((s>>24)*r.factor)/256:r.factor;
            switch(op) {
            case ADD: case ADD_SOLID: d=b04_blit_px_add(d,s,f); break;
            case CURVE: case FX_CURVE_COLOR: d=b04_blit_px_mul(d,s,f); break;
            case LERP: case FX_FADE_PAIR: d=b04_blit_px_blend(d,s,f); break;
            case TINT: case FX_TINT_PAIR: d=b04_b52_mul(d,s,f); break;
            case PAIR421: case FX_FILTER_PAIR: {
                auto ptr=(uint8_t*)&d;
                if(i+1<r.count) {
                    U pair[2]={s,fetch(r,p,i+1)};
                    if(op==PAIR421) b04_b52_pair_421(ptr,(const uint8_t*)pair);
                    else b04_b422_pair(ptr,s,pair[1]);
                    ++i;
                } else if(op==PAIR421) b04_b52_one_421(ptr,s);
                else b04_b422_one(ptr,s);
                break;
            }
            case COPY32: case FX_FILL_PAIR: case FX_FILTER: d=s; break;
            case FX_MASK_RGB: {
                // lifted 417AA6: signed arithmetic shift, 3 channels only
                for (U j=0;j<3;j++) {
                    auto &v=((uint8_t*)&d)[j];
                    int delta=int((r.aux>>(8*j))&255)-int(v);
                    v=uint8_t(int(v)+((delta*int(s&255))>>8));
                }
                break;
            }
            case FX_MASK_LERP: d=b04_blit_px_blend(d,s,p[r.aux+i]&255);break;
            case FX_ADD_FULL: t14_add_span((uint8_t*)&d,(uint8_t*)&s,4,T14_LINEAR,0,0,0);break;
            default: check(false,"unhandled oracle mode");
            }
        }
    }
}
