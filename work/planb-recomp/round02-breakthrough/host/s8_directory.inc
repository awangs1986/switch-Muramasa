/* One-shot, read-only directory staging for the existing T27 preload list.
 * T27's worker is the only producer. Never touch a guest pointer or live LRU
 * from it. The foreground still opens the file and builds the original index.
 * Only immutable game archives are supported, as in T27's payload cache. */
static int s8_same(const struct stat *a,const struct stat *b);
#include "s10_archive.inc"
#define S8_DIR_MAX 8u
#define S8_DIR_LIMIT (6u * 1024u * 1024u)
typedef struct {
    char path[T27_NPA_PATH_MAX];
    uint64_t key;
    struct stat stamp;
    uint8_t header[NPA_HEADER_BYTES];
    uint8_t *dir;
    uint32_t size;
    S10Index idx;
    FILE *pin;
    struct stat pin_stamp;
} S8Pending;

static S8Pending s8_pending[S8_DIR_MAX];
static unsigned s8_pending_n, s8_closed;
static uint32_t s8_held, s8_peak;
static volatile uint64_t s8_published, s8_used, s8_invalid, s8_bytes;

static int s8_same(const struct stat *a, const struct stat *b)
{
    return a->st_size == b->st_size && a->st_mtime == b->st_mtime &&
           a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

#include "s15_pin.inc"
#include "s20_font.inc"

/* Same exact normalized path as the already accepted member. Never add
 * an archive name that was not in the successful preload stream. */
static void s8_note(const char *path, uint64_t key)
{
    if (!(s8_mode & 1u)) return;
    size_t n = strlen(path);
    if (n <= 4u || n >= T27_NPA_PATH_MAX || strcmp(path+n-4, ".npa")) return;
    t27_ram_acquire();
    if (!s8_closed && s8_pending_n < S8_DIR_MAX) {
        unsigned i;
        for (i = 0; i < s8_pending_n; ++i)
            if (!strcmp(path, s8_pending[i].path)) break;
        if (i == s8_pending_n) {
            S8Pending *p = &s8_pending[s8_pending_n++];
            memcpy(p->path, path, n+1u);
            p->key = key;
        }
    }
    t27_ram_release();
}

/* Called after all scheduled payload reads and before closing worker FS.
 * Reopen after the previous stream, so a retired handle cannot be reused. */
static void s8_stage(void)
{
    if (!(s8_mode & 1u)) return;
    for (unsigned i=0; i<s8_pending_n && !t27_ram_stop_get(); ++i) {
        S8Pending *p = &s8_pending[i];
        uint8_t head[NPA_HEADER_BYTES];
        struct stat before, after;
        t27_ram_acquire();
        int wanted = !s8_closed && !p->dir && !t27_source_generation_locked(p->key);
        t27_ram_release();
        if (!wanted) continue;
        t27_preload_close_payload_file();
        if (stat(p->path, &before) || before.st_size < (long)sizeof head ||
            t27_preload_read_whole(p->path,0,head,sizeof head) != sizeof head ||
            memcmp(head,"NPA\x01",4) || head[15]>1 || head[16]>1) continue;
        uint32_t count=npa_u32(head+17), n=npa_u32(head+37);
        if (!count || count>100000u || !n || n>NPA_DIR_LIMIT ||
            (uint64_t)n+sizeof head > (uint64_t)before.st_size) continue;
        t27_ram_acquire();
        wanted = !s8_closed && n <= S8_DIR_LIMIT - s8_held;
        t27_ram_release();
        if (!wanted) continue;
        uint8_t *buf = (uint8_t *)malloc(n);
        if (!buf) continue;
        if (t27_preload_read_whole(p->path,sizeof head,buf,n) == n &&
            !stat(p->path,&after) && s8_same(&before,&after)) {
            S10Index prepared={0};
            s10_prepare(&prepared,head,buf,n);
            t27_ram_acquire();
            if (!s8_closed && !t27_ram_stop_get() && !p->dir &&
                !t27_source_generation_locked(p->key)) {
                p->idx=prepared;
                memset(&prepared,0,sizeof prepared);
                p->stamp = after;
                memcpy(p->header,head,sizeof head);
                p->size = n;
                p->dir = buf;
                if(s15_mode && p->idx.source_count>=8192u){
                    b04_t26_st32(&s15_raw,p->idx.source_count);
                    b04_t26_st32(&s15_kept,p->idx.count);
                    b04_t26_st32(&s15_valid_hint,(uint32_t)s15_ok_locked(p));
                    b04_t26_st32(&s15_hint,1u);
                }
                buf = NULL;
                s8_held += n;
                if (s8_held>s8_peak) s8_peak=s8_held;
                t27_npa_add64(&s8_published,1);
            }
            t27_ram_release();
            s10_free(&prepared);
        }
        free(buf);
    }
    t27_preload_close_payload_file();
    s20_stage();
}

/* Called under the existing archive lock, on an original cache miss.
 * On a miss no foreground pointer or metadata is changed. No worker join.
 * Ownership transfers once, then accounting/eviction are the original LRU's. */
static int s8_take(const char *path,B04NpaArchive *arc,S10Index *x,S10Measure *m)
{
    if (!(s8_mode & 1u)) return 0;
    S8Pending item;
    memset(&item,0,sizeof item);
    uint64_t t=s10_now();
    t27_ram_acquire();
    m->lock=s10_elapsed(t);t=s10_now();
    for (unsigned i=0; !s8_closed && i<s8_pending_n; ++i) {
        S8Pending *p = &s8_pending[i];
        if (!p->dir || strcmp(p->path,path)) continue;
        /* An unopened slot is a non-blocking reservation lookup. On a
         * miss leave the pending directory for normal S10 confirmation. */
        if(!arc->f && (s15_mode!=1u || !p->pin || !s15_ok_locked(p) ||
                       !s8_same(&p->pin_stamp,&p->stamp)))continue;
        item = *p;
        p->pin=NULL;
        memset(&p->idx,0,sizeof p->idx);
        p->dir = NULL;
        s8_held -= p->size;
        if (t27_source_generation_locked(item.key)) item.size = 0;
        break;
    }
    t27_ram_release();
    m->lookup=s10_elapsed(t);
    if (!item.dir) return 0;
    int ok=0;
    if(!arc->f && item.size && item.pin){
        arc->f=item.pin;
        item.pin=NULL;
        m->stamp=2u; /* confirmed at earlier foreground cache open */
        b04_p2_atomic_add(&s15_used,1u);
        ok=1;
    }else if(arc->f && item.size){
        ok=s10_confirm(path,arc->f,&item.stamp,&item.idx,m);
    }
    if(s15_mode==2u)s15_verify(&item,ok && m->stamp==1u);
    s15_drop(item.pin);
    if (!ok) {
        s10_free(&item.idx);
        free(item.dir);
        t27_npa_add64(&s8_invalid,1);
        return 0;
    }
    *x=item.idx;
    m->build=x->build_us;
    m->staged=1;
    arc->compressed=item.header[15];
    arc->encrypted=item.header[16];
    arc->key=npa_u32(item.header+7)*npa_u32(item.header+11);
    arc->count=npa_u32(item.header+17);
    arc->dir_size=item.size;
    arc->dir=item.dir;
    t27_npa_add64(&s8_used,1);
    t27_npa_add64(&s8_bytes,item.size);
    return 1;
}

/* Seal even if the producer has not yet reached the publish point. */
static void s8_seal(void)
{
    uint8_t *retired[S8_DIR_MAX]={0};
    S10Index idx[S8_DIR_MAX]={0};
    FILE *pins[S8_DIR_MAX]={0};
    if (!(s8_mode & 1u)) return;
    t27_ram_acquire();
    s8_closed=1;
    for (unsigned i=0; i<s8_pending_n; ++i) {
        pins[i]=s8_pending[i].pin;
        s8_pending[i].pin=NULL;
        retired[i]=s8_pending[i].dir;
        s8_pending[i].dir=NULL;
        idx[i]=s8_pending[i].idx;
        memset(&s8_pending[i].idx,0,sizeof(S10Index));
    }
    s8_held=0;
    t27_ram_release();
    for (unsigned i=0; i<S8_DIR_MAX; ++i){free(retired[i]);s10_free(idx+i);s15_drop(pins[i]);}
}
