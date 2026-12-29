static bool encode_cf(unsigned kind, const B04BlitHead *h,
                      const B04BlitRow *r, uint32_t x,
                      uint32_t *pool, uint32_t cap, uint32_t *used, GpuRow *out) {
    if (h->mode != 0 || r->n == 0) return false;
    if (kind != B04_BLIT_C2 && (r->n & 3u)) return false;
    uint32_t n = kind == B04_BLIT_C2 ? r->n : r->n / 4u;
    if (x >= GW || n > GW - x || n == 0 || r->F > 255u) return false;
    GpuRow g = { .x=x, .count=n, .factor=r->F };
    if (kind == B04_BLIT_A2 && r->variant == B04_BV_SOLID) {
        if (h->flags != 5u) return false;
        g.mode = ADD_SOLID;
        g.base = r->color;
        g.aux = r->color2;
    } else {
        if (r->S || h->flags == 5u) return false;
        if      (kind == B04_BLIT_A2) g.mode = ADD;
        else if (kind == B04_BLIT_F)  g.mode = LERP;
        else if (kind == B04_BLIT_C2) g.mode = CURVE;
        else return false;
        if (h->flags & 0x100u) g.mode |= USE_ALPHA;
        if (r->variant == B04_BV_PAGE && r->sbase) {
            g.phase = r->P;
            g.step = r->R;
            if (!pack_page(&g, r->sbase, b04_blit_src_avail(r->page),
                           pool, cap, used)) return false;
        } else if (r->variant == B04_BV_LINEAR && r->src) {
            // 现有 walk 已将 P 的整数部分计入 src。
            g.step = 65536u;
            if (!pack_page(&g, r->src, (size_t)n * 4u,
                           pool, cap, used)) return false;
        } else return false;
    }
    if (!row_ok(g, *used)) return false;
    *out = g;
    return true;
}
