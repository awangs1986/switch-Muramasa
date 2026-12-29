/* Only the lexically pure prefix is accelerated. Script effects and all
 * variable reads still flow through the original evaluator. */
static int m16_script_on(void) {
    return b04_m16_mode==M16_SCRIPT || b04_m16_mode==M16_ON ||
           b04_m16_mode==M16_PREFETCH || b04_m16_mode==M16_VERIFY;
}
static int m16_plain(unsigned c) {
    return c>=32 && c<=126 && c!='"' && c!=';' && c!='{' && c!=92;
}

static int m16_recipes_valid(void) {
    const uint8_t *r=m16.table+m16.count*M16_REC;
    for (unsigned i=0;i<4096;i++,r+=256) {
        unsigned n=r[0], k=0;
        if (!n) continue;
        if (n<4 || n>120 || !r[128] || r[128]>n ||
            (m16_u32(r+1)*2654435761u>>20)!=i) return 0;
        for (unsigned j=1;j<=n;j++) {
            if (!m16_plain(r[j])) return 0;
            if (r[j]!=' ' && r[129+k++]!=r[j]) return 0;
        }
        if (k!=r[128]) return 0;
    }
    return 1;
}

static const uint8_t *m16_recipe(const uint8_t *s,unsigned avail) {
    if (!m16.table || avail<5) return NULL;
    unsigned slot=m16_u32(s)*2654435761u>>20;
    const uint8_t *r=m16.table+m16.count*M16_REC+256*slot;
    unsigned n=r[0];
    if (!n || avail<=n || s[n]!=';' || memcmp(s,r+1,n)) return NULL;
    return r;
}

static void m16_observe(const uint8_t *src,unsigned consumed,const uint8_t *dst,
                        unsigned len,const uint8_t *r) {
    if (r) {
        M16_ADD(token_check,1);
        if (consumed!=1u+r[0] || len!=r[128] || dst[len] || memcmp(dst,r+129,len))
            M16_ADD(bad,1);
    }
#ifndef __SWITCH__
    if (m16.tokens && consumed>=5 && consumed<=121 && src[consumed-1]==';') {
        uint8_t line[121];
        for (unsigned i=0;i<consumed-1;i++) {
            if (!m16_plain(src[i])) return;
            line[i]=src[i];
        }
        line[consumed-1]=10;
        if (fwrite(line,1,consumed,m16.tokens)!=consumed) M16_ADD(bad,1);
    }
#endif
}

/* 0x4389F6 copies a terminated literal forward. Do not fold overlap,
 * non-contiguous spans, or writes with a diagnostic consumer. */
int b04_m16_literal(void) {
    if (!m16_script_on() || b04_m16_mode==M16_VERIFY || !m16_clean()) return 0;
    uint32_t src=g_eax,dst=g_edx+src;
    uint32_t limit=b04_blit_avail(src);
    if (!limit || !dst) return 0;
    if (limit>32768) limit=32768;
    uint8_t *p=b04_mem8_ptr(src);
    const uint8_t *end=memchr(p,0,limit);
    if (!end) return 0;
    uint32_t n=(uint32_t)(end-p)+1;
    if (src>UINT32_MAX-n || dst>UINT32_MAX-n || !(src+n<=dst || dst+n<=src) ||
        !b04_range_writable(dst,n) || b04_blit_avail(dst)<n) return 0;
    memcpy(b04_mem8_ptr(dst),p,n);
    g_eax=src+n;
    g_ecx&=0xffffff00u;
    M16_ADD(copied,1);
    return 1;
}

static unsigned m16_word(const uint8_t *s,unsigned avail);

/* At 43886B the original CRT classifier and '$' branch have already
 * executed. Keep the A/V cases in lifted code (different byte-register
 * writes). Only classify; never evaluate or memoize a dynamic expression. */
int b04_m16_classify(void) {
    if (!m16_script_on() || !m16_clean()) return 0;
    unsigned c=g_ecx&255u;
    if (c=='A' || c=='V') return 0;
    int early=(c=='#' || c=='(' || c=='+' || c=='-');
    int late=0;
    if (c=='M' || c=='C' || c=='L') {
        const char *name=c=='M'?"Message(":c=='C'?"Conquest(":"LockVideo(";
        uint8_t *p=NULL;
        size_t n=strlen(name);
        if (!b04_nat_span(g_eax,(uint32_t)n,&p) || p[0]!=c) return 0;
        int is_call=memcmp(p,name,n)==0;
        if (c=='L') late=is_call; else early=is_call;
    }
    int decision=early || late ? 1 : 2;
    if (b04_m16_mode==M16_VERIFY) return -decision;
    if (!early) {
        g_ebx=(g_ebx&0xffffff00u)|0x72u;
        g_edx=(g_edx&0xffffff00u)|c;
    }
    M16_ADD(classified,1);
    return decision;
}
void b04_m16_decision(int expected,int actual) {
    M16_ADD(class_check,1);
    if (expected!=-actual) M16_ADD(bad,1);
}
