#include "../t14_bands.inc"
static void t11_b52(const B04B52Row *r,unsigned y,unsigned xs,unsigned nb,unsigned wb)
{
    if (!t11_ours() || !t11.active) return;
    int lin=r->variant==B04_B52_V_LIN || r->variant==B04_B52_V_LIN_A;
    int page=r->variant==B04_B52_V_PAGE || r->variant==B04_B52_V_PAGE_A;
    int alpha=r->variant==B04_B52_V_LIN_A || r->variant==B04_B52_V_PAGE_A;
    if (r->variant==B04_B52_V_SOLID && !r->S && nb==wb && !(wb&3u) &&
        atomic_load_explicit(&b04_t15_mode,memory_order_relaxed) &&
        atomic_load_explicit(&b04_t15_fx_mode,memory_order_relaxed)) {
        T11Row *p=t11_geometry(y,xs,wb/4u,r->dst);
        if (!p) return;
        p->cmd.factor=r->F;
        p->cmd.mode=(r->kind==B04_B52_D2) ? T15_FX_TINT_PAIR : T15_FX_FILL_PAIR;
        p->cmd.base=r->color;
        p->cmd.aux=r->color2;
        return;
    }
    if (r->S || (!lin && !page) || nb!=wb || (wb&3u)) {
        if (r->S) ++t15_rej_det.s_nz;
        else if (nb!=wb || (wb&3u)) ++t15_rej_det.nb_ne_wb;
        else ++t15_rej_det.var_other;
        t11_reject(2);return;
    }
    T11Row *p=t11_geometry(y,xs,wb/4u,r->dst);
    if (!p) return;
    if (t14_cpu()) {
        t14_save_b52(r,y);
        if (!t11.active) return;
    }
    bool filter=r->kind==B04_B52_DRAW422 && page;
    p->cmd.factor=r->F;
    if (filter) p->cmd.mode=alpha?T11_BILERP_PAIR:T11_BILERP;
    else if (r->kind==B04_B52_D2) p->cmd.mode=TINT | (alpha?USE_ALPHA:0);
    else p->cmd.mode=alpha?PAIR421:COPY32;
    t11_source(p,r->src,r->sbase,r->tbl,r->page,r->page2,r->P,r->Q,r->R,filter);
}
