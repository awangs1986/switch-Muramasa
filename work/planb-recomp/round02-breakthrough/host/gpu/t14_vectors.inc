/* T14 opt-in device vectors. All data is synthetic and private. Run only
 * before the guest. Compare against the actual CPU kernels, including
 * neighbouring alpha tests, 16-bit wrapping, signed phases and odd tails. */
static void t11_vectors(void)
{
    if (b04_t11_mode!=T11_VERIFY ||
        !b04_p2_marker("sdmc:/muramasa/b04-t11-vectors.txt",NULL)) return;
    static const unsigned ops[]={ADD,ADD|USE_ALPHA,CURVE,CURVE|USE_ALPHA,
        LERP,LERP|USE_ALPHA,TINT,TINT|USE_ALPHA,ADD_SOLID,PAIR421,COPY32,
        T11_BILERP,T11_BILERP_PAIR};
    T11Draw *draw=calloc(1,sizeof(*draw));
    uint32_t *base=malloc(T11_FRAME_BYTES),*ref=malloc(T11_FRAME_BYTES);
    uint32_t *got=malloc(T11_FRAME_BYTES), *src=malloc((GW+2u)*8u);
    unsigned bad=0,n=0,fail=0;
    if (!draw || !base || !ref || !got || !src) {fail=1;goto done;}
    for (unsigned k=0;k<GW*GH;k++) base[k]=k*0xa23c25ebu+0x80f02000u;
    for (unsigned k=0;k<(GW+2u)*2u;k++) src[k]=k*0x5f1389e1u+0x10b8caf3u;
    uint32_t *src2=src+GW+2u;
    src[4]=0xffffffffu;src[5]=0xff00ffeeu;src[6]=0;src[7]=0x0000ffffu;
    draw->canvas=(uint8_t *)base;draw->va=1;
    for (unsigned i=0;i<sizeof(ops)/sizeof(ops[0]);i++) {
        memcpy(ref,base,T11_FRAME_BYTES);
        memset(draw->rows,0,sizeof(draw->rows));
        draw->touched=5; draw->pixels=0;
        unsigned op=ops[i]&255u;
        for (unsigned y=0;y<5;y++) {
            T11Row *p=&draw->rows[y];
            unsigned count=GW-2u-y*3u;
            unsigned w=y==4?255u:y*63u;
            uint32_t first=y==1?(count-1u)*65536u:0u;
            uint32_t step=y==1?0xffff0000u:y==2?0x9999u:0x10000u;
            GpuRow *r=&p->cmd;
            r->mode=ops[i];r->count=count;r->x=1;r->factor=w;
            r->phase=first;r->step=step;
            p->a=(const uint8_t *)src;p->n=GW+1u;
            if (op==ADD_SOLID) {r->base=src[4];r->aux=src[5];p->a=NULL;}
            if (op==T11_BILERP || op==T11_BILERP_PAIR) p->b=(const uint8_t *)src2;
            uint32_t *d=ref+GW*y+1;
            draw->pixels+=count;
            for (unsigned x=0;x<count;x++) {
                uint32_t ph=first+x*step,at=ph>>16;
                uint32_t s=src[at],weight=(ops[i]&USE_ALPHA)?((s>>24)*w)>>8:w;
                switch(op) {
                case ADD: d[x]=b04_blit_px_add(d[x],s,weight);break;
                case CURVE: d[x]=b04_blit_px_mul(d[x],s,weight);break;
                case LERP: d[x]=b04_blit_px_blend(d[x],s,weight);break;
                case TINT: d[x]=b04_b52_mul(d[x],s,weight);break;
                case COPY32: d[x]=s;break;
                case ADD_SOLID:
                    d[x]=b04_blit_px_add(d[x],x<(count&~15u)&&(x&1u)?r->aux:r->base,w);
                    break;
                case PAIR421:
                    if (x&1u) break;
                    if (x+1<count) {
                        uint32_t pair[2]={s,src[(ph+step)>>16]};
                        b04_b52_pair_421((uint8_t *)(d+x),(const uint8_t *)pair);
                    } else b04_b52_one_421((uint8_t *)(d+x),s);
                    break;
                default:
                    s=b04_b422_bilerp(src[at],src[at+1],src2[at],src2[at+1],
                                       (ph>>8)&255u,w);
                    if (op==T11_BILERP) d[x]=s;
                    else if (!(x&1u)) {
                        if (x+1<count) {
                            ph+=step;at=ph>>16;
                            uint32_t other=b04_b422_bilerp(src[at],src[at+1],
                                src2[at],src2[at+1],(ph>>8)&255u,w);
                            b04_b422_pair((uint8_t *)(d+x),s,other);
                        } else b04_b422_one((uint8_t *)(d+x),s);
                    }
                }
            }
        }
        T11Cost cost={0};
        if (!b04_t11_submit(draw,got,&cost) || cost.layers!=1u) {fail=1;break;}
        ++n;
        if (memcmp(ref,got,T11_FRAME_BYTES)) {
            unsigned k=0;while (k<GW*GH && ref[k]==got[k]) ++k;
            if (k<GW*GH) {
                char line[180];
                snprintf(line,sizeof(line),"T11_VECTOR_DIFF mode=%u k=%u want=%08x got=%08x",
                         ops[i],k,ref[k],got[k]); b04_sw_evidence(line);
            }
            ++bad;
        }
        /* Same source address, mutated data: a residency test must not
         * accept pointer equality as evidence that a texture is unchanged. */
        src[12]^=0x0180abffu;
    }
done:
    {
        char line[144];
        snprintf(line,sizeof(line),"T11_VECTORS n=%u bad=%u fail=%u",n,bad,fail);
        b04_sw_evidence(line);
    }
    if (bad || fail) t11.failed=1;
    b04_t11_cancel();
    free(src);free(base);free(got);free(ref);free(draw);
}
