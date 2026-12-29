/* One immutable selection per launch. No config reads in the frame loop. */
unsigned b04_t08_flags;

static void t08_emit(const char *s)
{
#ifdef __SWITCH__
    b04_sw_evidence(s);
#else
    fprintf(stderr, "%s\n", s);
#endif
}

static void t14_gate_init(void);
static void t14_core_init(void);
#ifdef B04_T14_ACCESS
static void t14_touch_init(void);
#endif
static void t14_call_mark(unsigned tid,uint32_t callee,uint32_t caller);
static void t14_v3_init(void);
static void t14_script_init(void);
static void t15_sidx_init(void);
static void t14_host_init(void);
void b04_t08_init(void)
{
    char line[128] = {0};
    unsigned flags = 0;
#ifdef __SWITCH__
    FILE *f = fopen("sdmc:/muramasa/b04-t08.txt", "rb");
    if (f) {
        if (!fgets(line, sizeof(line), f)) line[0] = 0;
        fclose(f);
    }
#else
    const char *v = getenv("B04_T08");
    if (v && strlen(v) < sizeof(line)) memcpy(line, v, strlen(v)+1);
#endif
    for (char *p = line; *p;) {
        p += strspn(p, ", +\r\n\t");
        if (!*p) break;
        char *end = p + strcspn(p, ", +\r\n\t");
        if (*end) *end++ = 0;
        if (!strcmp(p,"abi")) flags |= T08_ABI;
        else if (!strcmp(p,"vm")) flags |= T08_VM;
        else if (!strcmp(p,"dispatch")) flags |= T08_DISPATCH;
        else if (!strcmp(p,"rows")) flags |= T08_ROWS;
        else if (!strcmp(p,"all")) flags |= T08_ABI | T08_VM | T08_DISPATCH | T08_ROWS;
        else if (!strcmp(p,"measure")) flags |= T08_MEASURE;
        else if (!strcmp(p,"verify")) flags |= T08_VERIFY | T08_ABI | T08_VM | T08_DISPATCH | T08_ROWS;
        else { flags = 0; break; }
        p = end;
    }
    b04_t08_flags = flags;
    b04_t13_init();
    b04_t30a_init();
    b04_t14_add_init();
    b04_t14_geom_init();
    b04_t14_motion_init();
    b04_t14_rect_init();
    t14_gate_init();
    t14_core_init();
#ifdef B04_T14_ACCESS
    t14_touch_init();
#endif
    t14_v3_init();
    t14_index_init();
    t14_script_init();
    t15_sidx_init();
    b04_t14_record_init();
    t14_host_init();
    flags = b04_t08_flags;
    snprintf(line, sizeof(line), "T08_CONFIG abi=%u vm=%u dispatch=%u measure=%u verify=%u rows=%u",
             !!(flags&T08_ABI), !!(flags&T08_VM), !!(flags&T08_DISPATCH),
             !!(flags&T08_MEASURE), !!(flags&T08_VERIFY), !!(flags&T08_ROWS));
    t08_emit(line);
}

/* Each guest worker owns its heap allocation until exit. The main thread,
 * watched accesses, misaligned words and stack pivots use the old resolver.
 * Resolve once per worker lifetime, never cache by guest VA across threads. */
typedef struct {
    uint32_t va, size;
    uint8_t *ptr;

} T08Stack;
static T08Stack t08_stacks[B04_LIVE_MAX];
static volatile uint32_t t08_stack_checks[3], t08_stack_bad;

static uint32_t *t08_stack_word(unsigned tid, uint32_t va, unsigned op)
{
    if (!tid || tid >= B04_LIVE_MAX || b04_mem_bookkeeping ||
        b04_pc_diag_active || (va & 3u)) return NULL;
    T08Stack *s = &t08_stacks[tid];
    uint32_t off = va - s->va;
    if (!s->ptr || off > s->size - 4u) {
        return NULL;
    }
    uint32_t *p = (uint32_t *)(void *)(s->ptr + off);
    if (b04_t08_flags & T08_VERIFY) {
        b04_p2_atomic_add(&t08_stack_checks[op],1);
        if (p != b04_mem32_ptr(va)) {
            b04_p2_atomic_add(&t08_stack_bad,1);
            s->ptr = NULL;
        }
        return NULL; /* leave the actual operation to the reference implementation */
    }
    return p;
}

static void t14_clear_find(unsigned tid);
static void t14_stream_abandon(unsigned t);
static void t08_stack_end(unsigned tid)
{
    t14_clear_find(tid);
    t14_stream_abandon(tid);
    if (tid && tid < B04_LIVE_MAX) t08_stacks[tid].ptr = NULL;
}

/* Do not drop either old memory observation when diagnostics are active. */
void b04_t08_call_enter(uint32_t *expected,uint32_t sp,unsigned tid,uint32_t site)
{
    if (b04_t08_flags & T08_ABI) {
        uint32_t *p = t08_stack_word(tid,sp,2);
        if (p) {
            *expected=*p;
            if (b04_t08_flags&T08_MEASURE) t14_call_mark(tid,site,*expected);
            return;
        }
    }
    *expected = b04_read32(sp);
    b04_trace_call(site,b04_read32(sp),sp);
    if (b04_t08_flags&T08_MEASURE) t14_call_mark(tid,site,*expected);
}
