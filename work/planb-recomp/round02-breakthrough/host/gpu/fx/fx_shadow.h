#pragma once
#include <deko3d.h>
#include "fx_draw.h"

/* Dedicated, single-owner shadow queue. Do not borrow T15's resident replay
 * buffers, swapchain or any guest address. Caller supplies an uncached CPU
 * mapping for result, distinct blocks, and the full effects.dksh program.
 * The result is inspected only, never made visible. A failed submission
 * quarantines this context. Do not destroy/reuse it until queue retirement. */
typedef struct {
    DkQueue queue;
    DkCmdBuf cb;
    const DkShader *shader;
    DkMemBlock mem[4];
    DkFence fence;
    bool pending;
} FxShadow;
typedef enum { FX_REJECTED,FX_SUBMIT_ERROR,FX_MISMATCH,FX_IDENTICAL } FxResult;

static inline FxResult fx_compare(FxShadow *s,const FxBuilder *f,
                                  const uint32_t *before,const uint32_t *expected,
                                  uint32_t *first_bad_byte) {
    if (!fx_seal(f) || !s || !before || !expected || !first_bad_byte || !s->queue ||
        !s->cb || !s->shader || s->pending || !dkShaderIsValid(s->shader) ||
        dkQueueIsInErrorState(s->queue)) return FX_REJECTED;
    *first_bad_byte=UINT32_MAX;
    const uint32_t n=GW*GH*4u;
    const uint32_t sizes[4]={16u+f->batch->layers*GH*32u,
                             f->used?f->used*4u:4u,n,n};
    const uint32_t zero=0;
    const void *data[3]={f->batch,f->used?f->pool:&zero,before};
    for (unsigned i=0;i<4;i++) {
        if (!s->mem[i] || dkMemBlockGetSize(s->mem[i])<sizes[i] ||
            !dkMemBlockGetCpuAddr(s->mem[i])) return FX_REJECTED;
        for (unsigned j=0;j<i;j++) if (s->mem[i]==s->mem[j]) return FX_REJECTED;
    }
    for (unsigned i=0;i<3;i++) {
        memcpy(dkMemBlockGetCpuAddr(s->mem[i]),data[i],sizes[i]);
        if (dkMemBlockFlushCpuCache(s->mem[i],0,sizes[i])!=DkResult_Success)
            return FX_REJECTED;
    }
    dkCmdBufClear(s->cb);
    const DkShader *program[]={s->shader};
    dkCmdBufBindShaders(s->cb,DkStageFlag_Compute,program,1);
    for (unsigned i=0;i<4;i++) dkCmdBufBindStorageBuffer(s->cb,DkStage_Compute,i,
        dkMemBlockGetGpuAddr(s->mem[i]),sizes[i]);
    dkCmdBufDispatchCompute(s->cb,GW/16,GH/8,1);
    s->pending=true;
    dkQueueSubmitCommands(s->queue,dkCmdBufFinishList(s->cb));
    dkQueueSignalFence(s->queue,&s->fence,true);
    dkQueueFlush(s->queue);
    if (dkFenceWait(&s->fence,2000000000LL)!=DkResult_Success ||
        dkQueueIsInErrorState(s->queue)) return FX_SUBMIT_ERROR;
    s->pending=false;
    const uint8_t *gpu=(const uint8_t *)dkMemBlockGetCpuAddr(s->mem[3]);
    const uint8_t *cpu=(const uint8_t *)expected;
    if (!memcmp(cpu,gpu,n)) return FX_IDENTICAL;
    for (uint32_t i=0;i<n;i++) if (cpu[i]!=gpu[i]) { *first_bad_byte=i; break; }
    return FX_MISMATCH;
}
