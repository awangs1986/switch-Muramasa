#ifdef __SWITCH__
/* One foreground transfer from the S8/T27 loader. Never initialize stb or
 * touch guest state on a background thread. No file operation under lock. */
#define S20_FILE "sdmc:/muramasa/font.ttf"
#define S20_LIMIT (16u*1024u*1024u)
static unsigned s20_mode;
static struct {
    unsigned char *buf;
    struct stat stamp;
    int done;
} s20_pending;
static volatile uint32_t s20_ready,s20_accepted,s20_test,s20_bad,s20_drop,s20_bytes;
static volatile uint64_t s20_io,s20_active;
static void s20_start(void)
{
    const char *override=getenv("B04_FONT_FILE");
    if(!override || !*override){
        s20_mode=t14_switch_mode("sdmc:/muramasa/b04-s20.txt",NULL);
        if(!s20_mode && t14_switch_mode("sdmc:/muramasa/b04-s20-profile.txt",NULL))s20_mode=3u;
    }
}
static void s20_stage(void)
{
    if(!s20_mode || s20_mode==3u || t27_ram_stop_get())return;
    struct stat before={0},after={0};
    uint64_t start=b04_p2_now_us();
    if(stat(S20_FILE,&before) || before.st_size<64 || before.st_size>S20_LIMIT ||
       before.st_mtime<=0)return;
    size_t n=(size_t)before.st_size;
    unsigned char *buf=malloc(n);
    if(!buf)return;
    if(t27_preload_read_whole(S20_FILE,0,buf,n)==n &&
       !stat(S20_FILE,&after) && s8_same(&before,&after)){
        t27_ram_acquire();
        if(!s8_closed && !s20_pending.done && !s20_pending.buf && !t27_ram_stop_get()){
            s20_pending.stamp=after;
            s20_pending.buf=buf;
            buf=NULL;
            b04_t26_st32(&s20_bytes,(uint32_t)n);
            b04_t26_st32(&s20_ready,1u);
        }
        t27_ram_release();
    }
    free(buf);
    t08_add(&s20_io,b04_p2_now_us()-start);
}

/* Only read_file() is intercepted. The caller still owns the bytes and
 * performs the same font initialization, source selection and release.
 * A late preload never delays a foreground miss. */
typedef unsigned char *(*S20Read)(const char *,size_t *);
unsigned char *b04_s20_read_font(const char *path,size_t *length,S20Read original)
{
    if(!s20_mode || !(s8_mode&1u) || !path || !length || strcmp(path,S20_FILE))
        return original(path,length);
    int saved_errno=errno;
    uint64_t start=b04_p2_now_us();
    struct stat cached={0},actual={0};
    unsigned char *buf;
    t27_ram_acquire();
    buf=s20_pending.buf;
    cached=s20_pending.stamp;
    s20_pending.done=1;
    s20_pending.buf=NULL;
    t27_ram_release();
    if(buf){
        FILE *f=fopen(path,"rb");
        int valid=f && !fstat(fileno(f),&actual) && cached.st_mtime>0 &&
                  s8_same(&cached,&actual) && cached.st_size>=64 && cached.st_size<=S20_LIMIT;
        if(f)fclose(f);
        if(!valid){
            free(buf);buf=NULL;
            b04_p2_atomic_add(&s20_drop,1);
        }
    }
    errno=saved_errno;
    unsigned char *out;
    if(buf && s20_mode==1u){
        *length=(size_t)cached.st_size;
        out=buf;
        b04_p2_atomic_add(&s20_accepted,1);
    }else{
        out=original(path,length);
        if(buf){
            b04_p2_atomic_add(&s20_test,1);
            if(!out || *length!=(size_t)cached.st_size || memcmp(buf,out,*length))
                b04_p2_atomic_add(&s20_bad,1);
            free(buf);
        }
    }
    t08_add(&s20_active,b04_p2_now_us()-start);
    return out;
}

static void s20_finish(void)
{
    if(!s20_mode)return;
    t27_ram_acquire();
    unsigned char *buf=s20_pending.buf;
    s20_pending.buf=NULL;
    s20_pending.done=1;
    t27_ram_release();
    if(buf){free(buf);b04_p2_atomic_add(&s20_drop,1);}
    char line[208];
#define S20_VAL(k) ((unsigned)b04_t26_ld32(&s20_##k))
    snprintf(line,sizeof line,"S20_FONT mode=%u ready=%u bytes=%u taken=%u checked=%u bad=%u retired=%u worker_us=%llu front_us=%llu",
             s20_mode,S20_VAL(ready),S20_VAL(bytes),S20_VAL(accepted),S20_VAL(test),
             S20_VAL(bad),S20_VAL(drop),(unsigned long long)t08_add(&s20_io,0),
             (unsigned long long)t08_add(&s20_active,0));
#undef S20_VAL
    b04_sw_evidence(line);
}
#else
#define s20_start() ((void)0)
#define s20_stage() ((void)0)
#define s20_finish() ((void)0)
#endif
