#include <deko3d.h>

typedef struct {
    DkQueue q;
    DkCmdBuf cb;
    const DkShader *shader;
    DkMemBlock mem[4];           // commands, source pool, before, after
    DkFence fence;
    bool in_flight;              // 初始 false
} Replay;

static bool run_batch(Replay *r, const Batch *b, const uint32_t *pool,
                      uint32_t words, const uint32_t *before,
                      uint32_t *private_result) {
    if (!r || !b || !before || !private_result || !r->shader ||
        !r->q || !r->cb || r->in_flight || !dkShaderIsValid(r->shader) ||
        dkQueueIsInErrorState(r->q)) return false;
    if (!b->layers || b->layers > MAX_LAYERS ||
        (words && !pool) || words > UINT32_MAX/4u) return false;
    for (unsigned k = 0; k < b->layers; ++k)
        for (unsigned y = 0; y < GH; ++y)
            if (!row_ok(b->row[k][y], words)) return false;

    const uint32_t canvas = GW*GH*4u;
    uint32_t size[4] = {
        (uint32_t)(16u + b->layers*GH*sizeof(GpuRow)),
        words ? words*4u : 4u, canvas, canvas
    };
    uint32_t dummy = 0;
    const void *data[3] = { b, words ? pool : &dummy, before };
    for (unsigned i = 0; i < 4; ++i) {
        if (!r->mem[i] || dkMemBlockGetSize(r->mem[i]) < size[i] ||
            !dkMemBlockGetCpuAddr(r->mem[i])) return false;
        if (i < 3) {
            memcpy(dkMemBlockGetCpuAddr(r->mem[i]), data[i], size[i]);
            if (dkMemBlockFlushCpuCache(r->mem[i], 0, size[i])
                != DkResult_Success) return false;
        }
    }
    DkCmdBuf c = r->cb;
    dkCmdBufClear(c);
    const DkShader *program[] = { r->shader };
    dkCmdBufBindShaders(c, DkStageFlag_Compute, program, 1);
    for (unsigned i=0; i<4; ++i)
        dkCmdBufBindStorageBuffer(c, DkStage_Compute, i,
                                  dkMemBlockGetGpuAddr(r->mem[i]), size[i]);
    dkCmdBufDispatchCompute(c, (GW+15u)/16u, (GH+7u)/8u, 1);
    r->in_flight = true;
    dkQueueSubmitCommands(r->q, dkCmdBufFinishList(c));
    dkQueueSignalFence(r->q, &r->fence, true);
    dkQueueFlush(r->q);
    DkResult result = dkFenceWait(&r->fence, 100000000LL);
    if (result != DkResult_Success || dkQueueIsInErrorState(r->q))
        return false;            // 保留 in_flight，隔离本批全部资源
    r->in_flight = false;
    memcpy(private_result, dkMemBlockGetCpuAddr(r->mem[3]), canvas);
    return true;
}
