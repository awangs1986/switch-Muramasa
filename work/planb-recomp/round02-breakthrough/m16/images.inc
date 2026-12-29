/* The original caller creates a fresh 0x80-byte surface, tries the JPEG,
 * PNG and fallback decoders, then builds the row table at 0x464E14.
 * Only take the successful JPEG/PNG branch, before row-table creation. */
static int m16_clean(void) {
    return b04_native_leaves_enabled && (!b04_pc_diag_active || b04_t04_on) && !b04_mem_bookkeeping &&
           !watch_active && !startupinfo_watch_active && !M16_GET(bad);
}

static int m16_source(uint32_t file,uint8_t **src,unsigned *n) {
    if (!file || b04_blit_avail(file)<0x120u) return 0;
    *n=b04_read32(file+0x108u);
    uint32_t va=b04_read32(file+0x11cu);
    if (!va || *n<12 || *n>M16_MAX || !b04_nat_span(va,*n,src)) return 0;
    return !memcmp(*src,"\x89PNG\r\n\032\n",8) ||
           ((*src)[0]==255 && (*src)[1]==216 && (*src)[2]==255);
}

#ifndef __SWITCH__
static void m16_capture(const uint8_t *src,unsigned n,unsigned w,unsigned h,unsigned fmt,
                        const uint8_t *raw) {
    char path[1024];
    unsigned need=32u+n+w*h*4u;
    for (;;) {
        unsigned old=M16_GET(capture_bytes);
        if (need>(512u<<20)-old || M16_GET(captured)>=4096) {
            M16_ADD(capped,1); return;
        }
        if (m16_claim(&m16.capture_bytes,old,old+need)) break;
    }
    unsigned id=M16_ADD(captured,1);
    int len=snprintf(path,sizeof path,"%s/image-%06u.bin",m16.capture_dir,id);
    if (len<0 || (size_t)len>=sizeof path) { M16_ADD(bad,1); return; }
    uint32_t bytes=w*h*4u;
    uint32_t meta[]={n,w,h,fmt,m16_crc(src,n),m16_crc(raw,bytes)};
    FILE *f=fopen(path,"wbx");
    if (!f) { M16_ADD(bad,1); return; }
    int ok=fwrite("M16CAP01",1,8,f)==8 && fwrite(meta,1,sizeof meta,f)==sizeof meta &&
           fwrite(src,1,n,f)==n && fwrite(raw,1,bytes,f)==bytes;
    if (fclose(f) || !ok) M16_ADD(bad,1);
}
#endif

/* Shared display-surface materializer for M16 pack hits and the native
 * PNG/JPEG decoder (natimg.inc).  Only mutates a pristine guest object and
 * allocates through the guest's own aligned heap helper, reproducing the
 * original JPEG/PNG pixel-buffer allocation (including the two zeroed guard
 * rows and, for JPEG fmt 1, the 16-byte row padding). */
static int b04_surface_fill(uint32_t obj,unsigned w,unsigned h,unsigned fmt,
                            const uint8_t *pixels) {
    if (!w || !h || w>4096u || h>4096u || (uint64_t)w*h > ((16u<<20)/4u)) return 0;
    uint64_t stride64=(uint64_t)w*4u, bytes64=stride64*h;
    uint64_t alloc64=(fmt==1u ? ((stride64+12u)&~15ull) : stride64)*(uint64_t)(h+2u);
    if (bytes64>0xFFFFFFFFull || alloc64>0xFFFFFFFFull) return 0;
    /* Only mutate a pristine guest object. Allocate via the guest's own
     * aligned heap helper, including its zeroed overrun/guard rows. */
    if (!b04_range_writable(obj,0x80) || b04_read32(obj+0x30)!=0x466310u ||
        b04_read32(obj+0x28) || b04_read32(obj+0x2c) || b04_read32(obj+4) ||
        b04_read32(obj+8) || b04_read32(obj+12) || g_esp<128) return 0;
    uint32_t stride=(uint32_t)stride64, bytes=(uint32_t)bytes64;
    uint32_t alloc=(uint32_t)alloc64;
    B04CpuState saved=g_b04_cpu;
    int alloc_ok;
    g_eax=alloc;
    b04_push32(&g_esp,0x00466E88u);
    T27_ENTER(T27_PH_IMG_SURFACE_ALLOC, alloc, w, h);
    alloc_ok = b04_native_abi_call(0x00467560u,b04_alloc_aligned);
    T27_LEAVE(T27_PH_IMG_SURFACE_ALLOC);
    if (!alloc_ok) return 1;
    uint32_t ptr=g_eax;
    uint8_t *out=NULL;
    if (!ptr || !b04_nat_span(ptr,alloc,&out) || !b04_range_writable(ptr,alloc)) {
        if (ptr) {
            g_eax=ptr;
            b04_push32(&g_esp,0x00466FECu);
            if (!b04_native_abi_call(0x004675A0u,b04_free_aligned)) return 1;
        }
        g_b04_cpu=saved;
        return 0;
    }
    g_b04_cpu=saved;
    T27_ENTER(T27_PH_IMG_SURFACE_COPY, bytes, w, h);
    memcpy(out,pixels,bytes);
    T27_LEAVE(T27_PH_IMG_SURFACE_COPY);
    b04_t15_mark_immutable_va(ptr, bytes);
    b04_write16(obj+4,(uint16_t)fmt);
    b04_write32(obj+8,w); b04_write32(obj+12,h);
    b04_write32(obj+16,w); b04_write32(obj+20,h);
    b04_write32(obj+40,ptr);
#ifndef __SWITCH__
    /* The optimized path jumps over the legacy PNG/JPEG functions.
     * Check actual surface dimensions, storage and every copied byte. */
    if (t14_cached.enabled) {
        if (b04_read16(obj+4)!=(uint16_t)fmt || b04_read32(obj+8)!=w ||
            b04_read32(obj+12)!=h || b04_read32(obj+16)!=w || b04_read32(obj+20)!=h ||
            b04_read32(obj+40)!=ptr || memcmp(out,pixels,bytes))
            b04_p2_atomic_add(&t14_cached.mismatches,1);
        t08_add(&t14_cached.bytes,bytes);
        b04_p2_atomic_add(&t14_cached.images,1);
    }
#endif
    g_eax=1;
    return 1;
}

static int m16_fill(uint32_t obj,const M16Entry *e,const uint8_t *pixels) {
    if (!b04_surface_fill(obj,e->w,e->h,e->fmt,pixels)) return 0;
    M16_ADD(hit,1);
    return 1;
}

static int m16_image(uint32_t file,uint32_t obj,int post,uint64_t t_req) {
    unsigned n;
    uint8_t *src;
    if (!m16_clean() || !obj || b04_blit_avail(obj)<0x80 ||
        !m16_source(file,&src,&n)) {
        M16_ADD(rejected,1);
        m16_trace_push(post?3u:2u,6u,0,0,0,0,0,0,0,0,t_req,0,0,0,0,0,0);
        return 0;
    }
    unsigned w=0,h=0,fmt=0;
    uint8_t *pixels=NULL;
    if (post) {
        w=b04_read32(obj+8); h=b04_read32(obj+12); fmt=b04_read16(obj+4);
        if (!w || !h || w>4096 || h>4096 || w*h>M16_MAX/4u ||
            w!=b04_read32(obj+16) || h!=b04_read32(obj+20) ||
            (fmt!=1 && fmt!=7 && fmt!=0x101) || ((fmt==1)!=(src[0]==255)) ||
            !b04_nat_span(b04_read32(obj+40),w*h*4u,&pixels)) {
            M16_ADD(rejected,1);
            m16_trace_push(post?3u:2u,6u,0,0,n,0,0,0,0,0,t_req,0,0,0,0,0,0);
            return 0;
        }
#ifndef __SWITCH__
        if (b04_m16_mode==M16_CAPTURE) {
            uint64_t cf0=b04_p2_now_us();
            m16_capture(src,n,w,h,fmt,pixels);
            m16_trace_push(4u,10u,0,m16_crc(src,n),n,w,h,fmt,0,0,t_req,0,0,cf0,b04_p2_now_us(),0,0);
            return 0;
        }
#endif
    }
    if (!m16.count) return 0;
    uint32_t key=m16_crc(src,n);
    for (unsigned i=0;i<m16.count;i++) {
        const uint8_t *rec=m16.table+i*M16_REC;
        if (m16_u32(rec)!=key || m16_u32(rec+4)!=n) continue;
        M16Entry e=m16_entry(i);
        M16GetInfo gi;
        uint64_t tg0=b04_p2_now_us();
        uint64_t t04l=t04_phase_begin(T04_PACK_LOAD);
        uint8_t *buf;
        T27_ENTER(T27_PH_IMG_M16_LOAD, n, i, e.w);
        buf=m16_get(i,&gi);
        T27_LEAVE(T27_PH_IMG_M16_LOAD);
        t04_phase_end(T04_PACK_LOAD,t04l);
        if (!buf) {
            M16_ADD(invalid,1); M16_ADD(miss,1);
            m16_trace_push(post?3u:2u,4u,i,key,n,e.w,e.h,e.fmt,e.codec,gi.pref,t_req,gi.ld0,gi.ld1,0,b04_p2_now_us(),gi.read_us,gi.dec_us);
            return 0;
        }
        if (memcmp(src,buf,n)) { free(buf); continue; }
        if ((e.fmt==1)!=(src[0]==255)) {
            free(buf); M16_ADD(bad,1);
            m16_trace_push(post?3u:2u,5u,i,key,n,w?w:e.w,h?h:e.h,fmt?fmt:e.fmt,e.codec,gi.pref,t_req,gi.ld0,gi.ld1,tg0,b04_p2_now_us(),gi.read_us,gi.dec_us);
            return 0;
        }
        int handled=0;
        uint64_t tf0=b04_p2_now_us();
        if (post) {
            M16_ADD(checked,1);
            if (e.w!=w || e.h!=h || e.fmt!=fmt || memcmp(pixels,buf+n,w*h*4u)) {
                M16_ADD(bad,1);
                char line[144];
                snprintf(line,sizeof line,"M16_DIFF index=%u key=%08x w=%u h=%u fmt=%u",i,key,w,h,fmt);
                b04_sw_evidence(line);
                fprintf(stderr,"%s\n",line);
            }
            m16_trace_push(3u,(e.w==w && e.h==h && e.fmt==fmt)?7u:8u,i,key,n,w,h,fmt,e.codec,gi.pref,t_req,gi.ld0,gi.ld1,tf0,b04_p2_now_us(),gi.read_us,gi.dec_us);
        } else {
            { uint64_t t04f=t04_phase_begin(T04_IMG_FILL);
              T27_ENTER(T27_PH_IMG_M16_FILL, w?w:e.w, h?h:e.h, fmt?fmt:e.fmt);
              handled=m16_fill(obj,&e,buf+n);
              T27_LEAVE(T27_PH_IMG_M16_FILL);
              t04_phase_end(T04_IMG_FILL,t04f); }
            if (!handled) M16_ADD(rejected,1);
            M16_ADD(fill_n,1u);
            M16_ADD(fill_us,(uint32_t)(b04_p2_now_us()-tf0));
            m16_trace_push(2u,handled?(gi.pref?2u:1u):6u,i,key,n,e.w,e.h,e.fmt,e.codec,gi.pref,t_req,gi.ld0,gi.ld1,tf0,b04_p2_now_us(),gi.read_us,gi.dec_us);
        }
        free(buf);
        return handled;
    }
    M16_ADD(miss,1);
    m16_trace_push(post?3u:2u,3u,0,key,n,w,h,fmt,0,0,t_req,0,0,0,b04_p2_now_us(),0,0);
    return 0;
}

uint64_t b04_m16_begin(void) { t25_image_begin(); t26_phase_img_begin(); b04_t27_img_begin(); return b04_p2_now_us(); }

int b04_m16_try_image(uint32_t file,uint32_t obj) {
    if (b04_m16_mode!=M16_IMAGES && b04_m16_mode!=M16_ON && b04_m16_mode!=M16_PREFETCH)
        return 0;
    uint64_t start=b04_p2_now_us();
    if (b04_t08_flags&T08_MEASURE) b04_t08_enter(T08_S_M16IMG);
    int hit=m16_image(file,obj,0,start);
    if (b04_t08_flags&T08_MEASURE) b04_t08_leave(T08_S_M16IMG);
    M16_ADD(load_us,b04_p2_now_us()-start);
    if (hit) t25_image_end(1);
    return hit;
}
void b04_m16_end_image(uint32_t file,uint32_t obj,uint64_t start) {
    b04_t27_img_end();
    t25_image_end(0);
    t26_phase_img_end();
    uint64_t tend=b04_p2_now_us();
    M16_ADD(image_n,1);
    M16_ADD(image_us,tend-start);
    if (b04_m16_mode==M16_VERIFY || b04_m16_mode==M16_CAPTURE)
        (void)m16_image(file,obj,1,start);
    else if (b04_m16_mode==M16_PROFILE && m16.trace_on) {
        uint8_t *src=NULL; unsigned n=0; uint32_t key=0;
        if (m16_source(file,&src,&n)) key=m16_crc(src,n);
        m16_trace_push(1u,9u,0,key,n,
                       b04_read32(obj+8),b04_read32(obj+12),
                       (uint32_t)b04_read16(obj+4),0,0,
                       start,tend,tend,0,0,0,0);
    }
}
