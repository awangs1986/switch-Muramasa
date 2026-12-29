/* Bounded NSS node fast path. The existing b04_guest_read_avail query
 * answers zero for the second allocation of a shared page. The blitter's
 * read-span resolver also handles that page owner and the image window.
 * Only use it in this scan. Always reload the next link, class and name
 * from live memory. A node or token may be replaced by the next command. */
static unsigned t14_script_mode;
static volatile uint64_t t14_script_stats[10];
typedef struct {
    unsigned seen,typed,hits,partial,slow,secondary,checked,bad,direct,early,query;
} T14ScriptStats;

static void t14_script_init(void)
{
    char opt[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-script.txt","rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *env=getenv("B04_T14_SCRIPT");
    if (env && strlen(env)<sizeof(opt)) memcpy(opt,env,strlen(env)+1u);
#endif
    if (!strcmp(opt,"native")) t14_script_mode=1u;
    if (!strcmp(opt,"verify")) t14_script_mode=2u;
}
static void t14_script_merge(const T14ScriptStats *s)
{
    t08_add(t14_script_stats,1u);
    t08_add(t14_script_stats+1,s->seen);
    t08_add(t14_script_stats+2,s->typed);
    t08_add(t14_script_stats+3,s->hits);
    if (s->partial) t08_add(t14_script_stats+4,s->partial);
    if (s->slow) t08_add(t14_script_stats+5,s->slow);
    if (s->secondary) t08_add(t14_script_stats+6,s->secondary);
    if (s->checked) t08_add(t14_script_stats+7,s->checked);
    if (s->bad) t08_add(t14_script_stats+8,s->bad);
    if (s->direct) t08_add(t14_script_stats+9,s->direct);
    if (s->early) b04_p2_atomic_add(&t14_text_prefix,s->early);
    if (s->query) b04_p2_atomic_add(&t14_text_keys,s->query);
}

static void t14_script_report(void)
{
    if (!t14_script_mode) return;
    unsigned long long a[10];
    for (unsigned i=0;i<10u;++i) a[i]=(unsigned long long)t08_add(t14_script_stats+i,0);
    char line[310];
    snprintf(line,sizeof(line),"T14_SCRIPT mode=%u calls=%llu nodes=%llu typed=%llu fast=%llu "
             "long_key=%llu span_miss=%llu additional=%llu checked=%llu bad=%llu direct=%llu",
             t14_script_mode,a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7],a[8],a[9]);
    t08_emit(line);
}

static int t14_script_node(uint32_t node,uint32_t key,const uint8_t *token,uint32_t avail,
                           uint32_t *next,int *action,T14ScriptStats *stats)
{
    ++stats->seen;
    if (!token || node>UINT32_MAX-0x1eb7u || b04_mem_bookkeeping) {
        ++stats->slow; return 0;
    }
    /* Most list heads land in the second live range of a shared page.
     * Resolve the complete node with both owners before asking the generic
     * allocator. Do not introduce a locked lookup at every list node. */
    const uint8_t *p=t14_heap_known(node,0x1eb8u);
    if (p) ++stats->direct;
    else {
        if (b04_blit_src_avail(node)<0x1eb8u) {++stats->slow;return 0;}
        p=b04_mem8_ptr(node);
    }
    int typed=t08_word(p+0x1cu)==8u;
    int decision=0;
    if (typed) {
        ++stats->typed;
        int match;
        if (b04_t14_text && avail && t14_mismatch16(p+0x2cu,*token)) {
            ++stats->early;
            match=0;
            if (b04_t14_text==T14_ADD_VERIFY) {
                ++stats->query;
                match=t08_match(p+0x2cu,token,avail);
                if (match!=0) {++stats->bad;b04_p2_atomic_add(&t14_text_bad,1u);}
            }
        } else match=t08_match(p+0x2cu,token,avail);
        if (match<0) {++stats->partial;return 0;}
        if (match) {
            uint32_t kind=t08_word(p+4u);
            decision=(kind==0u || kind==0x16u || kind==0x11u ||
                      t08_word(p+0xdfcu)>=t08_word(p+0xdf8u))?2:1;
        }
    }
    uint32_t link=t08_word(p+0x1eb4u);
    ++stats->hits;
    if (t14_script_mode==2u || (b04_t08_flags&T08_VERIFY)) {
        if (b04_guest_read_avail(node)<0x1eb8u || !b04_guest_read_avail(key))
            ++stats->secondary;
        int ref_type=b04_read32(node+0x1cu)==8u;
        int ref=0;
        if (ref_type && b04_nat_lookup_node_matches(node,key)) {
            uint32_t kind=b04_read32(node+4u);
            ref=(kind==0u || kind==0x16u || kind==0x11u ||
                 b04_read32(node+0xdfcu)>=b04_read32(node+0xdf8u))?2:1;
        }
        ++stats->checked;
        if (p!=b04_mem8_ptr(node) || p+0x1eb4u!=b04_mem8_ptr(node+0x1eb4u) ||
            ref!=decision || link!=b04_read32(node+0x1eb4u) || ref_type!=typed)
            ++stats->bad;
        return 0; /* Fall through to the existing path for all decisions. */
    }
    *action=decision; *next=link;
    return typed?2:1;
}
