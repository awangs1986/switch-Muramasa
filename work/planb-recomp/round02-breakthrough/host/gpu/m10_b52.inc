static void m10_52_row(const B04B52Row *r,unsigned y,unsigned xs,
                       unsigned nb,unsigned wb) {
    if (!m10_ours() || !m10.open) return;
    uint32_t n=wb/4u;
    m10_row_meta(r->variant,n);
    if (!m10_collecting()) return;
    bool linear=r->variant==B04_B52_V_LIN_A || r->variant==B04_B52_V_LIN;
    bool page=r->variant==B04_B52_V_PAGE_A || r->variant==B04_B52_V_PAGE;
    bool alpha=r->variant==B04_B52_V_LIN_A || r->variant==B04_B52_V_PAGE_A;
    if (y>=GH || (xs&3u) || !n || n>GW || nb!=wb || xs>GW*4u-wb ||
        (!linear && !page) || r->S || m10.done>=MAX_LAYERS ||
        r->dst!=m10.base+y*GW*4u+xs ||
        !m10_source(r->src,r->sbase,r->P,r->R,n)) {
        if (r->dst!=m10.base+y*GW*4u+xs) m10.st_invalid_why=M10W_DST;
        else if (!linear && !page) m10.st_invalid_why=M10W_OP;
        else if (!m10_source(r->src,r->sbase,r->P,r->R,n)) m10.st_invalid_why=M10W_SRC;
        else m10.st_invalid_why=M10W_OP;
        m10.invalid=true; return;
    }
    GpuRow g={.x=xs/4u,.count=n,.factor=r->F};
    g.mode=(r->kind==B04_B52_DRAW421) ? (alpha?PAIR421:COPY32) :
                                         (alpha?(TINT|USE_ALPHA):TINT);
    g.phase=linear?0:r->P;
    g.step=linear?65536:r->R;
    if (!pack_page(&g,linear?r->src:r->sbase,linear?wb:b04_blit_src_avail(r->page),
                   m10.buf->pool,B04_POOL_WORDS,&m10.used) || !row_ok(g,m10.used)) {
        m10.invalid=true; m10.st_invalid_why=M10W_OP; return;
    }
    m10.buf->batch.row[m10.done][y]=g;
}
