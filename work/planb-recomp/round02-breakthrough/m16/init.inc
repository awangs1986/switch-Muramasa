static const char *const m16_modes[]={"off","profile","capture","verify","images","script","on","prefetch","index"};
static void m16_init(void) {
    char cfg[800],mode[24]={0};
    const char *root=guest_game_root();
    int n=snprintf(cfg,sizeof cfg,"%s/b04-m16.txt",root);
    if (n<0 || (size_t)n>=sizeof cfg) return;
    const char *env=getenv("B04_M16");
    if (env && *env) snprintf(mode,sizeof mode,"%s",env);
    else {
        FILE *f=fopen(cfg,"rb");
        if (!f) return;
        char other[2];
        int fields=fscanf(f,"%23s %1s",mode,other);
        fclose(f);
        if (fields!=1) return;
    }
    int selected=0;
    for (unsigned i=1;i<sizeof m16_modes/sizeof *m16_modes;i++)
        if (!strcmp(mode,m16_modes[i])) selected=(int)i;
    if (!selected) return;
    uint64_t start=b04_p2_now_us();
    if (selected==M16_CAPTURE) {
#ifdef __SWITCH__
        b04_sw_evidence("M16 capture is Windows only");
        return;
#else
        m16.capture_dir=getenv("B04_M16_CAPTURE");
        if (!m16.capture_dir || !*m16.capture_dir) return;
        n=snprintf(cfg,sizeof cfg,"%s/tokens-m3.txt",m16.capture_dir);
        if (n<0 || (size_t)n>=sizeof cfg || !(m16.tokens=fopen(cfg,"wbx"))) {
            fprintf(stderr,"M16 capture needs a new empty output directory\n");
            return;
        }
#endif
    } else if (selected!=M16_PROFILE) {
        n=snprintf(m16.path,sizeof m16.path,"%s/cache/m16/boot.m16",root);
        if (n<0 || (size_t)n>=sizeof m16.path || !m16_mount() || !m16_recipes_valid()) {
            fprintf(stderr,"M16 pack rejected; original path\n");
            b04_sw_evidence("M16 pack rejected; original path");
            return;
        }
    }
    if (selected==M16_VERIFY || selected==M16_INDEX || selected==M16_ON || selected==M16_PREFETCH)
        m16_index_mount();
    if (selected==M16_PREFETCH) m16_start();
    {
        int tr=0;
#ifndef __SWITCH__
        const char *te=getenv("B04_M16_TRACE");
        if (te && *te && strcmp(te,"0")) tr=1;
#else
        char tp[800];
        int tn=snprintf(tp,sizeof tp,"%s/b04-m16-trace.txt",root);
        if (tn>0 && (size_t)tn<sizeof tp) {
            FILE *tf=fopen(tp,"rb");
            if (tf) { int c=fgetc(tf); fclose(tf); if (c!=EOF && c!='0') tr=1; }
        }
#endif
        m16.trace_on=(uint32_t)tr;
    }
    M16_ADD(mount_us,b04_p2_now_us()-start);
    b04_m16_mode=selected;
    m16_swap(&m16.initialized,1);
    char line[180];
    snprintf(line,sizeof line,"M16_MOUNT mode=%s entries=%u worker=%u mount_us=%u",
        mode,m16.count,M16_GET(running),M16_GET(mount_us));
    fprintf(stderr,"%s\n",line);
    b04_sw_evidence(line);
}

void b04_m16_report(const char *stage) {
    if (!m16_claim(&m16.initialized,1,1)) return;
    char line[768];
    snprintf(line,sizeof line,
        "M16_STATS stage=%s mode=%s images=%u image_us=%u load_us=%u hit=%u miss=%u "
        "checked=%u bad=%u rejected=%u captured=%u capped=%u invalid=%u ready=%u prefetch_hit=%u "
        "scan_n=%u scan_us=%u eval_n=%u eval_us=%u recipe=%u recipe_check=%u "
        "word=%u word_check=%u literal=%u classify=%u class_check=%u npa_n=%u npa_us=%u idx_hit=%u idx_checked=%u idx_us=%u "
        "fill_n=%u fill_us=%u trace=%u tr_drops=%u t_us=%llu",
        stage,m16_modes[b04_m16_mode],M16_GET(image_n),M16_GET(image_us),M16_GET(load_us),
        M16_GET(hit),M16_GET(miss),M16_GET(checked),M16_GET(bad),M16_GET(rejected),
        M16_GET(captured),M16_GET(capped),M16_GET(invalid),M16_GET(ready_n),M16_GET(prefetched),M16_GET(scan_n),
        M16_GET(scan_us),M16_GET(eval_n),M16_GET(eval_us),M16_GET(token_hit),
        M16_GET(token_check),M16_GET(word_hit),M16_GET(word_check),M16_GET(copied),M16_GET(classified),M16_GET(class_check),
        M16_GET(npa_n),M16_GET(npa_us),M16_GET(idx_hit),M16_GET(idx_checked),M16_GET(idx_us),
        M16_GET(fill_n),M16_GET(fill_us),M16_GET(trace_on),m16tr.drops,
        (unsigned long long)b04_p2_now_us());
#ifndef __SWITCH__
    if (m16.tokens) fflush(m16.tokens);
#endif
    fprintf(stderr,"%s\n",line);
    b04_sw_evidence(line);
    if (m16.trace_on) {
        M16TraceRec buf[16];
        for (;;) {
            uint32_t n=0,i;
            m16_trace_lock();
            while (m16tr.tail!=m16tr.head && n<16u) {
                buf[n++]=m16tr.rec[m16tr.tail%(uint32_t)M16_TR_N];
                m16tr.tail++;
            }
            m16_trace_unlock();
            if (!n) break;
            for (i=0;i<n;i++) {
                const M16TraceRec *r=&buf[i];
                char tl[384];
                snprintf(tl,sizeof tl,
                    "M16_IMG kind=%u result=%u idx=%u key=%08x n=%u w=%u h=%u fmt=%u codec=%u pref=%u "
                    "t_req=%llu t_ld0=%llu t_ld1=%llu t_f0=%llu t_f1=%llu read_us=%u dec_us=%u",
                    r->kind,r->result,r->index,r->key,r->n,r->w,r->h,r->fmt,r->codec,r->pref,
                    (unsigned long long)r->t_req,(unsigned long long)r->t_ld0,(unsigned long long)r->t_ld1,
                    (unsigned long long)r->t_f0,(unsigned long long)r->t_f1,r->read_us,r->dec_us);
                fprintf(stderr,"%s\n",tl);
                b04_sw_evidence(tl);
            }
            if (n<16u) break;
        }
    }
}
