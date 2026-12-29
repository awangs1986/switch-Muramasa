/* The full span proof lives in t11_source. When an entire band shares
 * one positive 16.16 mapping, compile its horizontal groups just once.
 * Only a run whose every group and boundary is contiguous may issue a
 * linear load. Irregular groups retain the original four-pixel gather. */
typedef struct { uint16_t x, end, offset; uint8_t linear; } T14Run;
typedef struct {
    T14Run runs[GW/4];
    uint32_t count,phase,step,width;
    unsigned valid;
    uint64_t used_rows,eligible_rows,linear_pixels,groups[6];
} T14Map;
static T14Map t14_map;
static void t14_prepare_map(void)
{
    T14Map *m=&t14_map;
    m->valid=0;
    const T11Draw *d=&t11.draw;
    if (d->kind>=3u) return;
    unsigned y=0;
    while (y<GH && !d->rows[y].cmd.mode) ++y;
    if (y==GH) return;
    const B04BlitRow *r=&bands->cf[y];
    if (r->variant!=B04_BV_PAGE) return;
    uint32_t n=d->rows[y].cmd.count;
    m->eligible_rows+=d->touched;
    uint32_t dist=r->R>=65536u ? r->R-65536u : 65536u-r->R;
    unsigned bucket=!r->R?0:dist<=1024u?1:dist<=4096u?2:dist<=8192u?3:dist<=16384u?4:5;
    m->groups[bucket]+=d->pixels;
    if (!(b04_t14_options&2) || n<64u || (n&3u) || dist>8192u) return;
    m->phase=r->P; m->step=r->R; m->width=n; m->count=0;
    uint32_t linear=0;
    for (unsigned x=0;x<n;x+=4u) {
        uint32_t p=m->phase+x*m->step;
        uint32_t first=p>>16;
        bool contiguous=((p+3u*m->step)>>16)==first+3u;
        /* For fixed positive step near unity each increment is either
         * 0/1 or 1/2. Endpoints three apart therefore prove 1/1/1. */
        T14Run *prev=m->count ? &m->runs[m->count-1u] : NULL;
        if (prev && prev->linear==contiguous &&
            (!contiguous || first==(uint32_t)prev->offset+(x-prev->x))) {
            prev->end=(uint16_t)(x+4u);
        } else {
            T14Run *t=&m->runs[m->count++];
            t->x=(uint16_t)x; t->end=(uint16_t)(x+4u);
            t->linear=contiguous; t->offset=(uint16_t)first;
        }
        if (contiguous) linear+=4u;
    }
    if (m->count>40u || linear<n*3u/4u) return;
    /* Verify that all rows use this plan before advertising its coverage.
     * Distinct rows can point to different pages. */
    for (;y<GH;++y) {
        if (!d->rows[y].cmd.mode) continue;
        const B04BlitRow *row=&bands->cf[y];
        if (row->variant!=B04_BV_PAGE || !row->sbase || row->P!=m->phase ||
            row->R!=m->step || d->rows[y].cmd.count!=n) return;
    }
    m->valid=1;
    m->used_rows+=d->touched;
    m->linear_pixels+=(uint64_t)linear*d->touched;
}
static void t14_run_map(unsigned k,const B04BlitRow *row)
{
    const T14Map *m=&t14_map;
    uint32_t *dst=(uint32_t*)(void*)row->dst;
    const uint8_t *page=row->sbase;
    for (unsigned i=0;i<m->count;++i) {
        const T14Run *t=&m->runs[i];
        const uint32_t *linear=(const uint32_t*)(const void*)(page+4u*t->offset);
        uint32_t p=m->phase+m->step*t->x;
        for (unsigned x=t->x;x<t->end;x+=4u) {
            B04BlitQuad quad;
            const uint32_t *pixels;
            if (t->linear) {
                pixels=linear;
                linear+=4;
            } else {
                for (unsigned v=0;v<4u;++v) {
                    memcpy(&quad.px[v],page+(p>>16)*4u,4u);
                    p+=m->step;
                }
                pixels=quad.px;
            }
            if (k==B04_BLIT_A2) b04_blit_neon_add_4(dst+x,pixels,row->F,row->pa);
            else if (k==B04_BLIT_C2) b04_blit_neon_c2_4(dst+x,pixels,row->F,row->pa);
            else b04_blit_neon_blend_4(dst+x,pixels,row->F,row->pa);
        }
    }
}
