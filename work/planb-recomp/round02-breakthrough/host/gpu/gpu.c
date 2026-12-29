/* Plan B M9/M10. Window ownership stays with one backend for the entire run. */
#include <switch.h>
#include <deko3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "gpu.h"
#include "t30b_gpu_gate.h"
#include "gpu_shaders.h"
#include "blend_dispatch.inc"
#include "../m15_1.h"
#include "../t26_api.h"
#include "../s11_api.h"

extern void b04_sw_evidence(const char *);
enum { W=1024, H=576, NSLOT=3, UPLOAD=1280*720*4 };
typedef enum { EXACT, LINEAR, EASU, EASU_RCAS } ScaleMode;
static const char *const names[] = {"gpu_exact","gpu_linear","gpu_easu","gpu_fsr1"};
enum { FREE_SLOT, WRITING, READY, HELD };
typedef struct {
    DkMemBlock upload, ui, compare;
    DkCmdBuf cmd;
    DkImageView source, mid, wide_view;
    DkFence done, compute_done;
    atomic_uint state;
    bool busy, wide, overlay, verify, cursor, gpu_direct;
    uint32_t seq, guest_seq, content;
    uint64_t copy_ticks, submit_tick;
    /* PLANB-M15-1: publish/present timestamps for frames.csv. */
    uint64_t pub_tick, present_tick;
} FrameSlot;
typedef struct {
    DkQueue q;
    DkSwapchain swap;
    DkImageView color[2];
    DkGpuAddr images, samplers;
    const DkShader *vs,*exact,*linear,*easu,*rcas,*cursor;
    uint32_t out_w,out_h;
} Output;
static struct {
    DkDevice dev;
    DkMemBlock mem[128];
    unsigned count;
    DkShader shader[8];
    DkImage img[11];
    Output out;
    FrameSlot slot[NSLOT];
    FrameSlot *last;
    B04Cursor cursor;
    ScaleMode mode;
    atomic_uint published,shown,drops,phase;
    atomic_bool game;
    uint32_t serial, ui_draws, verify_left;
    atomic_uint skipped;
    bool fault;
    Replay replay;
} g;
static atomic_flag writer = ATOMIC_FLAG_INIT;
/* Two bits per physical slot in a diagnostic snapshot, never used for
 * admission. The terminal result remains the producer's actual decision. */
static void s11_full(unsigned seq)
{
    unsigned states=0;
    for(unsigned i=0;i<NSLOT;i++)
        states|=(atomic_load_explicit(&g.slot[i].state,memory_order_acquire)&3u)<<(2*i);
    b04_s11_stamp(seq,S11_STATES,states);
}
static bool t14_gpu_fifo;
static UEvent t14_gpu_free;
static atomic_uint t14_gpu_waiting;

/* PLANB T30-B: opt-in ordered-stop guard for GPU producers vs teardown.
 * Default OFF: marker sdmc:/muramasa/b04-t30b-gpu-guard.txt (Switch) or
 * B04_T30B_GPU_GUARD (host).  When OFF every publish/compute/exit branch
 * below is identical to the original path.  When ON, publish/compute enroll
 * in an in-flight count; exit first closes intake, waits boundedly for the
 * count to reach zero, and only then runs the original idle/destruction order.
 * Timeout quarantines all resources (no early free) and can be retried. */
#define T30B_GPU_GUARD_WAIT_US 1000000ull
static int t30b_gpu_guard_mode = -1;
static int t30b_gpu_guard_banner;
static int t30b_gpu_gate_ready;
static T30bGpuGate t30b_gate;

static int t30b_gpu_guard_enabled(void)
{
    if (t30b_gpu_guard_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t30b-gpu-guard.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T30B_GPU_GUARD");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t30b_gpu_guard_mode = on ? 1 : 0;
        if (on && !t30b_gpu_guard_banner) {
            static const char msg[] = "T30B_GPU_GUARD mode=native wait_ms=1000";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t30b_gpu_guard_banner = 1;
        }
    }
    return t30b_gpu_guard_mode;
}

static void t30b_gpu_gate_ensure(void)
{
    if (t30b_gpu_gate_ready) return;
    t30b_gate_init(&t30b_gate);
    t30b_gpu_gate_ready = 1;
}

/* Bounded exit-side wait only: producers never wait here.  Uses the platform
 * tick clock and a 1 ms sleep on the teardown thread; existing queue waits and
 * guest scheduling are untouched. */
static int t30b_gpu_wait_drain(void)
{
    uint64_t start, limit;
    if (t30b_gate_inflight(&t30b_gate) == 0u) return 1;
    start = armGetSystemTick();
    limit = (uint64_t)armGetSystemTickFreq();
    if (limit == 0ull) limit = 19200000ull;
    while (t30b_gate_inflight(&t30b_gate) != 0u) {
        if (armGetSystemTick() - start >= limit) return 0;
        svcSleepThread(1000000ull);
    }
    return 1;
}

static void t30b_gpu_report(const char *reason)
{
    char line[384];
    if (!t30b_gpu_guard_enabled()) return;
    snprintf(line, sizeof(line),
             "T30B_GPU_GUARD_REPORT reason=%s inflight=%u peak=%u "
             "admitted_publish=%u admitted_compute=%u rejected_publish=%u "
             "rejected_compute=%u close_calls=%u drains=%u timeouts=%u "
             "destroyed=%d quarantined=%d",
             reason,
             t30b_gate_inflight(&t30b_gate),
             atomic_load_explicit(&t30b_gate.peak_inflight,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.admitted_publish,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.admitted_compute,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.rejected_publish,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.rejected_compute,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.close_calls,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.drain_ok,
                                  memory_order_relaxed),
             atomic_load_explicit(&t30b_gate.drain_timeouts,
                                  memory_order_relaxed),
             t30b_gate_is_destroyed(&t30b_gate),
             t30b_gate_is_quarantined(&t30b_gate));
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

void b04_gpu_fifo_init(void)
{
    ueventCreate(&t14_gpu_free,true);
    t14_gpu_fifo=true;
}
static void t14_release_slot(FrameSlot *s)
{
    atomic_store_explicit(&s->state,FREE_SLOT,memory_order_release);
    if (t14_gpu_fifo && atomic_load(&t14_gpu_waiting)) ueventSignal(&t14_gpu_free);
}

static bool marker(const char *path) {
    FILE *f=fopen(path,"rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static DkMemBlock block(uint32_t size,uint32_t flags) {
    if (!size || g.count>=128 || size>UINT32_MAX-4095u) return NULL;
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m,g.dev,(size+4095u)&~4095u);
    m.flags=flags|DkMemBlockFlags_GpuCached;
    DkMemBlock b=dkMemBlockCreate(&m);
    if (b) g.mem[g.count++]=b;
    return b;
}
static DkCmdBuf cmd_buffer(void) {
    DkMemBlock b=block(65536,DkMemBlockFlags_CpuUncached);
    if (!b) return NULL;
    DkCmdBufMaker m;
    dkCmdBufMakerDefaults(&m,g.dev);
    DkCmdBuf c=dkCmdBufCreate(&m);
    if (c) dkCmdBufAddMemory(c,b,0,65536);
    return c;
}
static const DkShader *load(unsigned i,const uint8_t *bytes,uint32_t n) {
    DkMemBlock b=block(n+DK_SHADER_CODE_UNUSABLE_SIZE,
                       DkMemBlockFlags_Code|DkMemBlockFlags_CpuUncached);
    if (!b) return NULL;
    memcpy(dkMemBlockGetCpuAddr(b),bytes,n);
    DkShaderMaker m;
    dkShaderMakerDefaults(&m,b,0);
    dkShaderInitialize(&g.shader[i],&m);
    return dkShaderIsValid(&g.shader[i]) ? &g.shader[i] : NULL;
}
#define MODULE(i,name) load(i,code_##name,sizeof(code_##name))
#define SCALE(i,name) (o->out_h==720 ? MODULE(i,scale_##name##_720) : MODULE(i,scale_##name##_1080))

static bool image(unsigned i,DkImageView *v,unsigned w,unsigned h,DkImageFormat format,
                  uint32_t flags,DkImageDescriptor *desc) {
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m,g.dev);
    m.format=format; m.flags=flags;
    m.dimensions[0]=w; m.dimensions[1]=h;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout,&m);
    uint64_t bytes=dkImageLayoutGetSize(&layout);
    if (!bytes || bytes>UINT32_MAX) return false;
    DkMemBlock b=block((uint32_t)bytes,DkMemBlockFlags_Image);
    if (!b) return false;
    dkImageInitialize(&g.img[i],&layout,b,0);
    dkImageViewDefaults(v,&g.img[i]);
    if (desc) dkImageDescriptorInitialize(desc,v,false,false);
    return true;
}

static bool create_present(const uint8_t arrow[16][16]) {
    Output *o=&g.out;
    bool dock=marker("sdmc:/muramasa/b04-1080p.txt") &&
              appletGetOperationMode()==AppletOperationMode_Console;
    o->out_w=dock?1920:1280; o->out_h=dock?1080:720;
    o->vs=MODULE(0,fullscreen);
    o->cursor=MODULE(1,cursor);
    o->linear=SCALE(2,linear);
    o->exact=SCALE(3,exact);
    if (!o->vs || !o->linear || !o->cursor || !o->exact) return false;
#ifdef B04_HAVE_FSR1
    if (g.mode>=EASU) o->easu=SCALE(4,easu);
    if (g.mode==EASU_RCAS) o->rcas=SCALE(5,rcas);
#endif
    if ((g.mode>=EASU && !o->easu) || (g.mode==EASU_RCAS && !o->rcas))
        g.mode=LINEAR;
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm,g.dev);
    qm.flags &= ~DkQueueFlags_Compute;
    o->q=dkQueueCreate(&qm);
    if (!o->q) return false;
    DkMemBlock table=block(4096,DkMemBlockFlags_CpuUncached);
    if (!table) return false;
    DkImageDescriptor *id=dkMemBlockGetCpuAddr(table);
    DkSamplerDescriptor *sd=(void*)((uint8_t *)id+1024);
    o->images=dkMemBlockGetGpuAddr(table);
    o->samplers=o->images+1024;
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter=sampler.magFilter=DkFilter_Linear;
    sampler.wrapMode[0]=sampler.wrapMode[1]=DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize(sd,&sampler);
    if (g.mode==EXACT && marker("sdmc:/muramasa/b04-gpu-compare.txt"))
        g.verify_left=30;
    for (unsigned i=0;i<NSLOT;i++) {
        FrameSlot *s=&g.slot[i];
        s->upload=block(UPLOAD,DkMemBlockFlags_CpuCached);
        s->ui=block(4096,DkMemBlockFlags_CpuUncached);
        s->cmd=cmd_buffer();
        if (!s->upload || !s->ui || !s->cmd) return false;
        uint32_t *u=dkMemBlockGetCpuAddr(s->ui);
        for (unsigned j=0;j<256;j++) u[2+j]=arrow[j/16][j%16];
        if (!image(i,&s->source,W,H,DkImageFormat_BGRA8_Unorm,0,id+i) ||
            !image(i+6,&s->wide_view,1280,720,DkImageFormat_RGBA8_Unorm,0,id+6+i))
            return false;
        if (g.mode==EASU_RCAS &&
            !image(i+3,&s->mid,o->out_w,o->out_h,DkImageFormat_RGBA8_Unorm,
                   DkImageFlags_UsageRender,id+3+i)) return false;
        if (g.verify_left) {
            s->compare=block(o->out_w*o->out_h*4,DkMemBlockFlags_CpuUncached);
            if (!s->compare) return false;
        }
    }
    for (unsigned i=0;i<2;i++)
        if (!image(9+i,&o->color[i],o->out_w,o->out_h,DkImageFormat_RGBA8_Unorm,
                   DkImageFlags_UsageRender|DkImageFlags_UsagePresent,NULL)) return false;
    DkImage const *backs[]={&g.img[9],&g.img[10]};
    NWindow *window=nwindowGetDefault();
    if (!window) return false;
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm,g.dev,window,backs,2);
    o->swap=dkSwapchainCreate(&sm);
    return o->swap!=NULL;
}

static void readback_and_ui(DkCmdBuf c, const Output *o, FrameSlot *s, int back) {
    if (s->verify) {
        DkCopyBuf buf={dkMemBlockGetGpuAddr(s->compare),0,0};
        DkImageRect rect={0,0,0,o->out_w,o->out_h,1};
        dkCmdBufBarrier(c,DkBarrier_Full,DkInvalidateFlags_Image);
        dkCmdBufCopyImageToBuffer(c,&o->color[back],&rect,&buf,0);
        dkCmdBufBarrier(c,DkBarrier_Full,0);
    }
    if (!s->cursor) return;
    uint32_t *u=dkMemBlockGetCpuAddr(s->ui);
    DkScissor sc={u[0],u[1],16,16};
    if (sc.x+16>o->out_w) sc.width=o->out_w-sc.x;
    if (sc.y+16>o->out_h) sc.height=o->out_h-sc.y;
    const DkShader *pair[]={o->vs,o->cursor};
    dkCmdBufSetScissors(c,0,&sc,1);
    dkCmdBufBindShaders(c,DkStageFlag_GraphicsMask,pair,2);
    dkCmdBufBindStorageBuffer(c,DkStage_Fragment,0,dkMemBlockGetGpuAddr(s->ui),4096);
    dkCmdBufDraw(c,DkPrimitive_Triangles,3,1,0,0);
}
#include "present_draw.inc"

static const char safe_path[]="sdmc:/muramasa/b04-gpu-safe.txt";
static void mark_fault(const char *reason) {
    b04_sw_evidence(reason);
    FILE *f=fopen(safe_path,"a");
    if (f) { fprintf(f,"%s\n",reason); fclose(f); }
}
static void compare_exact(FrameSlot *s) {
    const uint32_t *src=dkMemBlockGetCpuAddr(s->upload);
    const uint32_t *got=dkMemBlockGetCpuAddr(s->compare);
    unsigned w=g.out.out_w,h=g.out.out_h,first=UINT32_MAX,bad=0;
    for (unsigned y=0;y<h;y++) for (unsigned x=0;x<w;x++) {
        uint32_t v=src[(y*H/h)*W+x*W/w];
        uint32_t ref=0xff000000u|((v&255u)<<16)|(v&0xff00u)|((v>>16)&255u);
        if (ref!=got[y*w+x]) {
            if (!bad) first=y*w+x;
            bad++;
        }
    }
    char line[160];
    snprintf(line,sizeof line,"M9_EXACT seq=%u pixels=%u mismatch=%u first=%u",
             s->seq,w*h,bad,first);
    if (bad) mark_fault(line);
    else b04_sw_evidence(line);
    s->verify=false;
}

static int cmp_ticks(const void *a,const void *b) {
    uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;
    return (x>y)-(x<y);
}
#include "s11_m9.inc"

bool b04_gpu_publish(const uint8_t *pixels,unsigned w,unsigned h,unsigned pitch,bool overlay,
                     uint32_t guest_seq,uint32_t content) {
    uint64_t m15_t0;
    bool t30b_entered=false;
    bool t30b_drop_counted=false,writer_owned=false;
    if(!overlay)b04_s11_stamp(guest_seq,S11_UPLOAD,armGetSystemTick());
    FrameSlot *s=NULL;
    bool ok=false;
    if (!pixels || !w || !h || w>1280 || h>720 || pitch<w*4 ||
        (overlay && (w!=1280 || h!=720))) {
        if(!overlay)b04_s11_stamp(guest_seq,S11_FAIL,S11_SHAPE);
        return false;
    }
    if (t30b_gpu_guard_enabled()) {
        if (!t30b_gate_initialized(&t30b_gate) ||
            !t30b_gate_enter(&t30b_gate,T30B_GATE_KIND_PUBLISH)) {
            if(!overlay)b04_s11_stamp(guest_seq,S11_FAIL,S11_CLOSED);
            return false;
        }
        t30b_entered=true;
    }
    m15_t0 = m15_enabled() ? armGetSystemTick() : 0u;
    if (atomic_flag_test_and_set_explicit(&writer,memory_order_acquire)) {
        if (!overlay) { ++g.drops; t30b_drop_counted=true; b04_s11_stamp(guest_seq,S11_FAIL,S11_BUSY); }
        goto finish;
    }
    writer_owned=true;
    if (overlay && g.game) goto finish;
    /* The queue is consumed on another core without the writer flag.
     * Back pressure is opt-in and bounded. Never wait on overlays or
     * recycle an image that the device still owns. */
    uint64_t blocked=0;
    for (;;) {
        for (unsigned i=0;i<NSLOT;i++) {
            unsigned state=FREE_SLOT;
            if (atomic_compare_exchange_strong(&g.slot[i].state,&state,WRITING)) {
                s=&g.slot[i]; break;
            }
        }
        if (s || overlay || !t14_gpu_fifo) break;
        if (!blocked) {
            blocked=armGetSystemTick();
            atomic_store(&t14_gpu_waiting,1u);
            continue; /* recheck slots after advertising the waiter */
        }
        uint64_t elapsed=armGetSystemTick()-blocked;
        if (elapsed>=960000u) break;
        uint64_t ns=(960000u-elapsed)*10000u/192u;
        (void)waitSingle(waiterForUEvent(&t14_gpu_free),ns>2000000u?2000000u:ns);
    }
    if (blocked) {
        atomic_store(&t14_gpu_waiting,0u);
        b04_sw_gpu_waited(blocked,s==NULL);
    }
    if(blocked && !overlay)b04_s11_stamp(guest_seq,S11_WAIT,armGetSystemTick()-blocked);
    if (!s) {
        if(!overlay){s11_full(guest_seq);b04_s11_stamp(guest_seq,S11_FAIL,S11_FULL);}
        goto finish;
    }
    if(!overlay)b04_s11_stamp(guest_seq,S11_SLOT,1u+(unsigned)(s-g.slot));
    uint64_t begin=armGetSystemTick();
    s->overlay=overlay;
    s->wide=w!=W || h!=H;
    s->gpu_direct=false;
    uint8_t *dst=dkMemBlockGetCpuAddr(s->upload);
    if (s->wide && !overlay) {
        // Noncanonical guest sizes take the compatibility path, never EASU.
        for (unsigned y=0;y<720;y++) {
            const uint8_t *row=pixels+(size_t)(y*h/720)*pitch;
            for (unsigned x=0;x<1280;x++,dst+=4) {
                const uint8_t *p=row+4*(x*w/1280);
                dst[0]=p[2]; dst[1]=p[1]; dst[2]=p[0]; dst[3]=255;
            }
        }
    } else if (pitch==w*4) memcpy(dst,pixels,(size_t)pitch*h);
    else for (unsigned y=0;y<h;y++)
        memcpy(dst+(size_t)y*w*4,pixels+(size_t)y*pitch,w*4);
    if (dkMemBlockFlushCpuCache(s->upload,0,s->wide?UPLOAD:W*H*4)!=DkResult_Success) {
        if(!overlay)b04_s11_stamp(guest_seq,S11_FAIL,S11_FLUSH);
        s->state=FREE_SLOT; goto finish;
    }
    s->copy_ticks=armGetSystemTick()-begin;
    if (m15_t0 != 0u) {
        m15_phase_accum(M15_PH_GPU_UPLOAD, s->copy_ticks, 1u);
    }
    s->guest_seq=guest_seq;
    s->content=content;
    s->seq=++g.serial;
    s->pub_tick=armGetSystemTick();
    if (!overlay) { g.game=true; ++g.published; b04_s11_stamp(guest_seq,S11_READY,s->pub_tick); }
    atomic_store_explicit(&s->state,READY,memory_order_release);
    ok=true;
finish:
    if(writer_owned)atomic_flag_clear_explicit(&writer,memory_order_release);
    if (!ok && !overlay && !t30b_drop_counted) ++g.drops;
    if (m15_t0 != 0u) {
        m15_phase_accum(M15_PH_GPU_PUBLISH,
                        armGetSystemTick()-m15_t0, 1u);
    }
    if (t30b_entered) t30b_gate_leave(&t30b_gate);
    return ok;
}

static FrameSlot *next_ready(void) {
    FrameSlot *best=NULL;
    for (unsigned i=0;i<NSLOT;i++) {
        FrameSlot *s=&g.slot[i];
        if (s->state==READY && (!best || (t14_gpu_fifo ?
            (int32_t)(s->seq-best->seq)<0 : (int32_t)(s->seq-best->seq)>0))) best=s;
    }
    return best;
}
B04Stats b04_gpu_stats(void) {
    return (B04Stats){g.published,g.shown,g.drops,g.phase,g.skipped};
}

bool b04_gpu_pump(B04Cursor cursor) {
    uint64_t pump_start=armGetSystemTick();
    if (g.fault) return false;
    if (dkQueueIsInErrorState(g.out.q)) goto fault;
    for (unsigned i=0;i<NSLOT;i++) {
        FrameSlot *s=&g.slot[i];
        if (s->state!=HELD) continue;
        if (s->busy) {
            uint64_t t_fence = m15_enabled() ? armGetSystemTick() : 0u;
            DkResult r=dkFenceWait(&s->done,0);
            if (t_fence != 0u) {
                m15_phase_accum(M15_PH_GPU_FENCE,
                                armGetSystemTick()-t_fence,1u);
            }
            if (r==DkResult_Timeout) continue;
            if (r!=DkResult_Success) goto fault;
            s->busy=false;
            if (!s->overlay && !s->wide && b04_t26_route_enabled())
                b04_t26_route_capture(dkMemBlockGetCpuAddr(s->upload),
                                      s->guest_seq, s->present_tick);
            if (s->verify) compare_exact(s);
        }
        if (g.last!=s) t14_release_slot(s);
    }
    bool changed=cursor.visible!=g.cursor.visible ||
                 (cursor.visible && (cursor.x!=g.cursor.x || cursor.y!=g.cursor.y));
    if (!next_ready() && !(changed && g.last && !g.last->overlay && !g.last->busy))
        return false;
    g.phase=2;
    uint64_t s11_acquire=armGetSystemTick();
    uint64_t t_acquire = m15_enabled() ? s11_acquire : 0u;
    int back=dkQueueAcquireImage(g.out.q,g.out.swap);
    if (t_acquire != 0u) {
        m15_phase_accum(M15_PH_GPU_ACQUIRE,
                        armGetSystemTick()-t_acquire,1u);
    }
    if (back<0 || back>=2) goto fault;
    uint64_t t=armGetSystemTick();
    FrameSlot *s=next_ready();
    bool fresh=s!=NULL;
    if (fresh) {
        if(!s->overlay){
            b04_s11_stamp(s->guest_seq,S11_PUMP,pump_start);
            b04_s11_stamp(s->guest_seq,S11_ACQUIRE,s11_acquire);
            b04_s11_stamp(s->guest_seq,S11_GOT,t);
        }
        s->state=HELD;
        for (unsigned i=0;!t14_gpu_fifo && i<NSLOT;i++) {
            FrameSlot *old=&g.slot[i];
            if (old->state==READY && (int32_t)(s->seq-old->seq)>0) {
                if (!old->overlay) {
                    ++g.skipped;
                    b04_sw_gpu_result(old->guest_seq,old->content,old->pub_tick,0u,0u,false);
                }
                t14_release_slot(old);
            }
        }
        g.last=s;
    } else { s=g.last; ++g.ui_draws; }
    g.phase=3;
    g.cursor=cursor;
    s->cursor=!s->overlay && cursor.visible && cursor.x<W && cursor.y<H;
    uint32_t *u=dkMemBlockGetCpuAddr(s->ui);
    u[0]=cursor.x*g.out.out_w/W;
    u[1]=cursor.y*g.out.out_h/H;
    s->verify=fresh && !s->wide && g.verify_left;
    if (s->verify) --g.verify_left;
    uint64_t t_record = m15_enabled() ? armGetSystemTick() : 0u;
    record_present(&g.out,s,(unsigned)(s-g.slot),back,g.mode);
    if (t_record != 0u) {
        m15_phase_accum(M15_PH_GPU_RECORD,
                        armGetSystemTick()-t_record,1u);
    }
    if (dkQueueIsInErrorState(g.out.q)) goto fault;
    if (m15_enabled()) {
        uint32_t content=0;
        if (fresh) {
            const uint8_t *px=dkMemBlockGetCpuAddr(s->upload);
            unsigned fw=s->wide?1280u:W, fh=s->wide?720u:H;
            content=m15_fingerprint(px,fw,fh,fw*4u);
        }
        m15_frame(fresh?s->seq:0u, fresh?s->pub_tick:0u, t,
                  s->present_tick, content, fresh?0:1,
                  (uint32_t)atomic_load_explicit(&g.drops,memory_order_relaxed),
                  g.skipped, 0u);
    }
    if (fresh && !s->overlay) {
        ++g.shown;
        b04_sw_gpu_result(s->guest_seq,s->content,s->pub_tick,t,s->present_tick,true);
        if (!s->verify && !s->wide)
            s11_m9_sample(names[g.mode],s->copy_ticks+s->submit_tick-t,armGetSystemTick(),s->guest_seq);
    }
    g.phase=0;
    return true;
fault:
    g.fault=true;
    mark_fault("M9 queue failure, cpu on restart");
    return false;
}

#include "t11.h"
#include "t09_resident.inc"
#include "t15_resident.inc"
#include "fx/t29b_gpu.inc"
static bool prepare_compute(void) {
    Replay *r=&g.replay;
    r->shader=MODULE(6,blend_batch);
    DkQueueMaker m;
    dkQueueMakerDefaults(&m,g.dev);
    m.flags=DkQueueFlags_Compute|DkQueueFlags_MediumPrio;
    r->q=dkQueueCreate(&m);
    r->cb=cmd_buffer();
    if (!r->q || !r->cb || !r->shader) return false;
    uint32_t pool_words=(t11_requested || t15_requested)?T11_WORDS:B04_POOL_WORDS;
    uint32_t size[]={sizeof(Batch),pool_words*4,W*H*4,W*H*4};
    for (unsigned i=0;i<4;i++) {
        r->mem[i]=block(size[i],i==3?DkMemBlockFlags_CpuUncached:DkMemBlockFlags_CpuCached);
        if (!r->mem[i]) return false;
    }
    return true;
}
bool b04_gpu_compute(const Batch *b,const uint32_t *pool,uint32_t words,
                     const uint32_t *before,uint32_t *after) {
    bool ok;
    if (t30b_gpu_guard_enabled()) {
        if (!t30b_gate_initialized(&t30b_gate) ||
            !t30b_gate_enter(&t30b_gate,T30B_GATE_KIND_COMPUTE)) return false;
        ok=run_batch(&g.replay,b,pool,words,before,after);
        if (!ok && g.replay.in_flight) mark_fault("M10 compute queue error, cpu on restart");
        t30b_gate_leave(&t30b_gate);
        return ok;
    }
    ok=run_batch(&g.replay,b,pool,words,before,after);
    if (!ok && g.replay.in_flight) mark_fault("M10 compute queue error, cpu on restart");
    return ok;
}

bool b04_gpu_init(const uint8_t arrow[16][16]) {
    if (t30b_gpu_guard_enabled()) t30b_gpu_gate_ensure();
    if (marker(safe_path)) {
        b04_sw_evidence("M9 safe mode active=cpu, M10 disabled");
        return false;
    }
    char choice[32]="cpu";
    FILE *f=fopen("sdmc:/muramasa/b04-present.txt","rb");
    if (f) { (void)fscanf(f,"%31s",choice); fclose(f); }
    bool present=false;
    for (unsigned i=0;i<4;i++) if (!strcmp(choice,names[i])) {
        present=true; g.mode=(ScaleMode)i;
    }
    /* PLANB-56 M12: a capture request alone must not bring up deko3d.  The
     * CPU presenter calls b04_m10_init_cpu() instead, so M10 measures exactly
     * the path the game would use with no markers at all. */
    bool t15_req=t15_request()!=0u && present && !marker("sdmc:/muramasa/b04-m10.txt");
    bool t11=!t15_req && t11_request() && !marker("sdmc:/muramasa/b04-m10.txt");
    if (t11 && t11_requested>=T11_BANDS_VERIFY) {
        char note[160];
        b04_t11_mode=t11_requested;
        snprintf(note,sizeof(note),"T14_BANDS mode=%u helpers=%u mask=%u range=%u-%u limit=%u live=%u options=%u",
                 t11_requested,b04_t14_helpers,b04_t11_mask,b04_t11_from,b04_t11_until,b04_t11_limit,
                 b04_t14_live,b04_t14_options);
        b04_sw_evidence(note);
        t11=false;  /* CPU rows do not require a GPU device or a readback. */
        t11_requested=0;
    }
    if (!present && !t11) {
        b04_sw_evidence("M9 active=cpu");
        return false;
    }
    bool compute=t15_req || t11 || (present && b04_m10_init());
    DkDeviceMaker m;
    dkDeviceMakerDefaults(&m);
    g.dev=dkDeviceCreate(&m);
    if (!g.dev) { b04_sw_evidence("M9 device unavailable, cpu"); b04_m10_end(); return false; }
    if (present && !create_present(arrow)) {
        b04_sw_evidence("M9 initialisation failed, cpu");
        b04_gpu_exit();
        return false;
    }
    if (compute) {
        if (!prepare_compute() || (t11 && !t11_open()) || (t15_req && !t15_open())) {
            b04_sw_evidence("M10/T15 unavailable, keep NEON");
            b04_m10_end();
        }
    }
    char msg[128];
    snprintf(msg,sizeof msg,"M9 requested=%s active=%s output=%ux%u compare=%u",
             choice,present?names[g.mode]:"cpu",present?g.out.out_w:1280,
             present?g.out.out_h:720,g.verify_left);
    b04_sw_evidence(msg);
    return present;
}
void b04_gpu_exit(void) {
    int t30b_guard = t30b_gpu_guard_enabled();
    if (t30b_guard) {
        if (!t30b_gpu_gate_ready) t30b_gpu_gate_ensure();
        if (t30b_gate_is_destroyed(&t30b_gate)) {
            t30b_gpu_report("already_destroyed");
            return;
        }
        t30b_gate_begin_close(&t30b_gate);
        if (!t30b_gpu_wait_drain()) {
            t30b_gate_note_timeout(&t30b_gate);
            t30b_gpu_report("timeout_quarantine");
            return;  // keep all resources untouched for a later retry
        }
        t30b_gate_note_drained(&t30b_gate);
    }
    b04_t15_shutdown();
    b04_t29b_gpu_shutdown();
    b04_t11_mode=0;
    if (!b04_t11_release()) {
        b04_sw_evidence("T11_QUARANTINE reason=active_draw");
        if (t30b_guard) t30b_gpu_report("t11_quarantine");
        return;
    }
    free(t11q.expected); t11q.expected=NULL;
    b04_m10_end();
    if (!g.dev) {
        if (t30b_guard) t30b_gpu_report("no_device");
        return;
    }
    if (g.fault || g.replay.in_flight || b04_t29b_gpu_quarantined()) {
        if (t30b_guard) t30b_gpu_report("fault_quarantine");
        return;  // quarantine until process exit
    }
    if (g.out.q) {
        dkQueueWaitIdle(g.out.q);
        for (unsigned i=0;i<NSLOT;i++)
            if (g.slot[i].verify) compare_exact(&g.slot[i]);
    }
    if (g.replay.q) dkQueueWaitIdle(g.replay.q);
    if (g.out.swap) dkSwapchainDestroy(g.out.swap);
    for (unsigned i=0;i<NSLOT;i++)
        if (g.slot[i].cmd) dkCmdBufDestroy(g.slot[i].cmd);
    if (g.replay.cb) dkCmdBufDestroy(g.replay.cb);
    if (g.out.q) dkQueueDestroy(g.out.q);
    if (g.replay.q) dkQueueDestroy(g.replay.q);
    while (g.count) dkMemBlockDestroy(g.mem[--g.count]);
    dkDeviceDestroy(g.dev);
    g.dev=NULL;
    if (t30b_guard) {
        t30b_gate_mark_destroyed(&t30b_gate);
        t30b_gpu_report("destroyed");
    }
}
