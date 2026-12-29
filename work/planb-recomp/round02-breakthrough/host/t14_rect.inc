#include <stdbool.h>
/* Bounded list passes inside 4584A0. Never cache a pointer across a call
 * or use a previous frame's eligibility. The last iteration is still run
 * by the lifted code. In verify mode predict a single step, run the
 * original code and compare both scratch stores and live outputs.
 */
unsigned b04_t14_rect;
typedef struct {
    uint8_t *writes;
    uint32_t a,c,d,bp;
} T14RectCheck;
static T14RectCheck rect_ref[B04_LIVE_MAX];
static volatile uint32_t rect_advanced[2],rect_checked[2],rect_bad,rect_miss[2];

void b04_t14_rect_init(void)
{
    char opt[18]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-rect.txt","rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_RECT");
    if (v && strlen(v)<sizeof(opt)) memcpy(opt,v,strlen(v)+1);
#endif
    if (!strcmp(opt,"native")) b04_t14_rect=T14_ADD_NATIVE;
    if (!strcmp(opt,"verify")) b04_t14_rect=T14_ADD_VERIFY;
}

/* Read only through live heap page owners. Do not dereference anything
 * the reference loop would have declined. Every miss falls back at the
 * current node. No linear heap search on this path. */
static B04_ALWAYS_INLINE uint8_t *t14_heap_known(uint32_t va,uint32_t width)
{
    uint32_t off=va-b04_fast_heap_base;
    if (off>=(b04_fast_heap_pages<<B04_HEAP_PAGE_SHIFT)) return NULL;
    uint32_t pg=off>>B04_HEAP_PAGE_SHIFT;
    for (unsigned i=0;i<2u;++i) {
        uint16_t idx=i?b04_heap_page_owner2[pg]:b04_heap_page_owner[pg];
        if (!idx || idx==B04_HEAP_PAGE_SLOW) continue;
        const GuestHeapAlloc *a=&heap_allocs[idx-1u];
        if (a->active && a->used && a->native_ptr && width<=a->guest_size &&
            va-a->guest_va<=a->guest_size-width) {
            T14_TOUCH(va,width,(uint8_t*)a->native_ptr+(va-a->guest_va),T14_KNOWN);
            return (uint8_t*)a->native_ptr+(va-a->guest_va);
        }
    }
    return NULL;
}
static B04_ALWAYS_INLINE uint8_t *t14_rect_ptr(uint32_t va,unsigned n,uint32_t sp)
{
    if (va>UINT32_MAX-n || t14_overlap(va,n,sp+0x18u,8u)) return NULL;
    return t14_heap_known(va,n);
}

/* Entry after the test for a non-null next link. Keep the final object
 * (and all unsupported cases) on the reference path to establish flags.
 * A store into this node or the next one invalidates the lookahead. */
void b04_t14_rect_clear(void)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX || !t13_fast_ok() || obj_watch_on || g_ecx ||
        g_esp>UINT32_MAX-0x30u) return;
    uint32_t cursor=g_eax,n=0;
    bool check=b04_t14_rect==T14_ADD_VERIFY;
    while (n<512u) {
        uint8_t *node=t14_heap_known(cursor,28u);
        if (!node) break;
        uint32_t object=t08_word(node+12u), next=t08_word(node+24u);
        if (object>UINT32_MAX-0x9ecu || next>UINT32_MAX-28u) break;
        uint32_t va=object+0x9e4u;
        if (t14_overlap(va,8u,cursor,28u) || t14_overlap(va,8u,next,28u) ||
            t14_overlap(va,8u,g_esp,0x30u)) break;
        uint8_t *dst=t14_heap_known(va,8u),*after=t14_heap_known(next,28u);
        if (!dst || !after || !t08_word(after+24u)) break;
        ++n;
        if (check) {
            T14RectCheck *ref=&rect_ref[tid];
            ref->writes=dst; ref->a=next; ref->c=0; ref->d=object;
            break;
        }
        t13_store32(dst+4u,0);
        t13_store32(dst,0);
        cursor=next;
    }
    if (!check) g_eax=cursor;
    if (n) b04_p2_atomic_add(&rect_advanced[0],n);
    else b04_p2_atomic_add(&rect_miss[0],1);
}

/* Read-only branch prefix at 458573. Only admit the exact branches that
 * jump to 4589BD without changing the visible clip or object. ECX may be
 * changed by the flag tests, so it is part of the prediction. */
static B04_ALWAYS_INLINE int t14_rect_discard(uint32_t object,uint32_t sp,uint32_t *out)
{
    if (object>UINT32_MAX-0x1260u) return 0;
    uint8_t *p=t14_rect_ptr(object+0x1200u,4u,sp);
    if (!p) return 0;
    uint32_t desc=t08_word(p);
    if (!desc) return 1;
    if (desc>UINT32_MAX-0x2cu) return 0;
    p=t14_rect_ptr(desc+8u,4u,sp);
    if (!p) return 0;
    if (!(t08_word(p)&0x100u)) return 1;
    p=t14_rect_ptr(desc+0x28u,4u,sp);
    if (!p) return 0;
    uint32_t flags=t08_word(p);
    if (flags>UINT32_MAX-6u) return 0;
    p=t14_rect_ptr(flags+4u,2u,sp);
    if (!p) return 0;
    uint32_t type=(uint16_t)t13_i16(p);
    if ((type&0x100u) || type==8u) { *out=type; return 1; }
    p=t14_rect_ptr(object+0x125cu,4u,sp);
    if (!p) return 0;
    uint32_t method=t08_word(p);
    if (method==0x454bd0u || method==0x454be0u || method==0x454c00u) {
        *out=method; return 1;
    }
    p=t14_rect_ptr(desc+0x18u,1u,sp);
    if (!p || *p==255u) return 0;
    *out=method;
    return 1;
}

void b04_t14_rect_filter(void)
{
    unsigned tid=(unsigned)b04_thread_id;
    uint32_t sp=g_esp;
    if (!tid || tid>=B04_LIVE_MAX || !t13_fast_ok() || obj_watch_on ||
        sp>UINT32_MAX-0x30u) return;
    const T08Stack *slot=&t08_stacks[tid];
    uint32_t off=sp-slot->va;
    if (!slot->ptr || off>=slot->size || slot->size-off<0x20u) return;
    uint8_t *scratch=slot->ptr+off+0x18u;
    bool check=b04_t14_rect==T14_ADD_VERIFY;
    uint32_t cursor=t08_word(scratch+4u),c=g_ecx,n=0;
    while (n<512u) {
        uint8_t *node=t14_rect_ptr(cursor,24u,sp);
        if (!node) break;
        uint32_t object=t08_word(node+12u),next=t08_word(node+20u);
        uint32_t changed=c;
        if (!t14_rect_discard(object,sp,&changed)) break;
        /* The previous link must be readable and nonterminal. */
        uint8_t *prior=t14_rect_ptr(next,24u,sp);
        if (!prior || !t08_word(prior+20u)) break;
        ++n;
        if (check) {
            T14RectCheck *ref=&rect_ref[tid];
            ref->writes=scratch; ref->a=next; ref->c=changed; ref->d=cursor;
            ref->bp=object;
            break;
        }
        t13_store32(scratch,object);
        t13_store32(scratch+4u,next);
        cursor=next;
        c=changed;
    }
    /* The remaining original iteration starts by replacing EAX, EBP, EDX.
     * It re-establishes all flags and the last stack writes. */
    if (!check) g_ecx=c;
    if (n) b04_p2_atomic_add(&rect_advanced[1],n);
    else b04_p2_atomic_add(&rect_miss[1],1);
}

void b04_t14_rect_compare(unsigned pass,uint32_t bp)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX) return;
    T14RectCheck *ref=&rect_ref[tid];
    if (!ref->writes) return;
    if (g_eax!=ref->a || g_ecx!=ref->c || g_edx!=ref->d ||
        t08_word(ref->writes)!=(pass?ref->bp:0u) ||
        t08_word(ref->writes+4u)!=(pass?ref->a:0u) ||
        (pass && bp!=ref->bp)) b04_p2_atomic_add(&rect_bad,1);
    ref->writes=NULL;
    b04_p2_atomic_add(&rect_checked[pass],1);
}
void b04_t14_rect_report(void)
{
    if (!b04_t14_rect) return;
    char line[224];
    snprintf(line,sizeof(line),"T14_RECT mode=%u clear=%u filter=%u clear_verify=%u filter_verify=%u "
             "ref_clear=%u ref_filter=%u bad=%u",b04_t14_rect,
             b04_p2_atomic_add(&rect_advanced[0],0),b04_p2_atomic_add(&rect_advanced[1],0),
             b04_p2_atomic_add(&rect_checked[0],0),b04_p2_atomic_add(&rect_checked[1],0),
             b04_p2_atomic_add(&rect_miss[0],0),b04_p2_atomic_add(&rect_miss[1],0),
             b04_p2_atomic_add(&rect_bad,0));
    t08_emit(line);
}
