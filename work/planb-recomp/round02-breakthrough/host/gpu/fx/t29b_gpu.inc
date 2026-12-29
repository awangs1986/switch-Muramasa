/* T29-B private deko3d shadow backend. Included once from host/gpu/gpu.c.
 * It owns only its queue, command buffer and private copied buffers; it never
 * writes guest memory, never touches T15/M9 queues, and is never opened unless
 * the default-OFF b04-t29b.txt=shadow switch is present and a 419210 helper
 * call actually reaches the shadow hook.  On any queue/fence failure this
 * context is quarantined; resources are not destroyed or reused. */
#include "t29b_add.h"

typedef struct {
    bool tried;
    bool opened;
    bool pending;
    bool faulted;
    bool quarantine;
    DkShader shader;
    DkQueue queue;
    DkCmdBuf cb;
    DkMemBlock mem[4];
    DkFence fence;
} T29bGpuState;

static T29bGpuState t29b_gpu;

static bool b04_t29b_gpu_open(void) {
    if (t29b_gpu.tried) return t29b_gpu.opened && !t29b_gpu.faulted;
    t29b_gpu.tried = true;
    if (!g.dev) return false;
    DkMemBlock code = block(sizeof(code_t29b_add) + DK_SHADER_CODE_UNUSABLE_SIZE,
                            DkMemBlockFlags_Code | DkMemBlockFlags_CpuUncached);
    if (!code) goto fail;
    memcpy(dkMemBlockGetCpuAddr(code), code_t29b_add, sizeof(code_t29b_add));
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, code, 0);
    dkShaderInitialize(&t29b_gpu.shader, &sm);
    if (!dkShaderIsValid(&t29b_gpu.shader)) goto fail;

    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, g.dev);
    qm.flags = DkQueueFlags_Compute | DkQueueFlags_MediumPrio;
    t29b_gpu.queue = dkQueueCreate(&qm);
    if (!t29b_gpu.queue) goto fail;
    t29b_gpu.cb = cmd_buffer();
    if (!t29b_gpu.cb) goto fail;

    t29b_gpu.mem[0] = block(32u, DkMemBlockFlags_CpuCached);
    t29b_gpu.mem[1] = block(T29B_MAX_BYTES, DkMemBlockFlags_CpuCached);
    t29b_gpu.mem[2] = block(T29B_MAX_BYTES, DkMemBlockFlags_CpuCached);
    t29b_gpu.mem[3] = block(T29B_MAX_BYTES, DkMemBlockFlags_CpuUncached);
    for (unsigned i = 0; i < 4u; ++i) {
        if (!t29b_gpu.mem[i] || !dkMemBlockGetCpuAddr(t29b_gpu.mem[i])) goto fail;
    }
    if (dkMemBlockGetSize(t29b_gpu.mem[1]) < T29B_MAX_BYTES ||
        dkMemBlockGetSize(t29b_gpu.mem[2]) < T29B_MAX_BYTES ||
        dkMemBlockGetSize(t29b_gpu.mem[3]) < T29B_MAX_BYTES) goto fail;
    t29b_gpu.opened = true;
    return true;
fail:
    if (t29b_gpu.cb) dkCmdBufDestroy(t29b_gpu.cb);
    if (t29b_gpu.queue) dkQueueDestroy(t29b_gpu.queue);
    t29b_gpu.cb = NULL;
    t29b_gpu.queue = NULL;
    t29b_gpu.opened = false;
    t29b_gpu.faulted = true;
    b04_sw_evidence("T29B_GPU_UNAVAILABLE reason=init fallback=cpu");
    return false;
}

int b04_t29b_gpu_submit(const T29bCmd *cmd, const uint32_t *src,
                        const uint32_t *before, uint32_t *after) {
    if (!cmd || !before || !after) return T29B_REJECTED;
    if (t29b_gpu.faulted || t29b_gpu.pending) return T29B_GPU_ERROR;
    if (cmd->words == 0u || cmd->words > T29B_MAX_WORDS || !cmd->words) return T29B_REJECTED;
    if (cmd->mode != T29B_CMD_SOLID && cmd->mode != T29B_CMD_PAGE &&
        cmd->mode != T29B_CMD_LINEAR) return T29B_REJECTED;
    if (cmd->mode != T29B_CMD_SOLID && !src) return T29B_REJECTED;
    uint32_t src_words = 0;
    if (cmd->mode == T29B_CMD_LINEAR) src_words = cmd->words;
    else if (cmd->mode == T29B_CMD_PAGE) {
        int64_t delta = cmd->step <= INT32_MAX ? (int64_t)cmd->step :
                        (int64_t)cmd->step - 4294967296LL;
        int64_t end = (int64_t)cmd->phase + delta * (int64_t)(cmd->words - 1u);
        if (end < 0 || end > 4294967295LL) return T29B_REJECTED;
        uint32_t a = cmd->phase >> 16, b = (uint32_t)end >> 16;
        uint32_t hi = a > b ? a : b;
        if (hi >= T29B_MAX_WORDS) return T29B_REJECTED;
        src_words = hi + 1u;
    }
    if (!b04_t29b_gpu_open()) return T29B_UNAVAILABLE;
    uint32_t bytes = cmd->words * 4u;
    uint32_t src_bytes = src_words ? src_words * 4u : 4u;
    uint32_t sizes[4] = {32u, src_bytes, bytes, bytes};
    uint32_t zero = 0u;
    const void *src_data = src_words ? (const void *)src : (const void *)&zero;
    memcpy(dkMemBlockGetCpuAddr(t29b_gpu.mem[0]), cmd, 32u);
    memcpy(dkMemBlockGetCpuAddr(t29b_gpu.mem[1]), src_data, src_bytes);
    memcpy(dkMemBlockGetCpuAddr(t29b_gpu.mem[2]), before, bytes);
    for (unsigned i = 0; i < 3u; ++i) {
        if (dkMemBlockFlushCpuCache(t29b_gpu.mem[i], 0, sizes[i]) != DkResult_Success)
            return T29B_GPU_ERROR;
    }
    dkCmdBufClear(t29b_gpu.cb);
    const DkShader *program[] = {&t29b_gpu.shader};
    dkCmdBufBindShaders(t29b_gpu.cb, DkStageFlag_Compute, program, 1);
    for (unsigned i = 0; i < 4u; ++i) {
        dkCmdBufBindStorageBuffer(t29b_gpu.cb, DkStage_Compute, i,
                                  dkMemBlockGetGpuAddr(t29b_gpu.mem[i]), sizes[i]);
    }
    dkCmdBufDispatchCompute(t29b_gpu.cb, (cmd->words + 63u) / 64u, 1u, 1u);
    t29b_gpu.pending = true;
    dkQueueSubmitCommands(t29b_gpu.queue, dkCmdBufFinishList(t29b_gpu.cb));
    dkQueueSignalFence(t29b_gpu.queue, &t29b_gpu.fence, true);
    dkQueueFlush(t29b_gpu.queue);
    if (dkFenceWait(&t29b_gpu.fence, 2000000000LL) != DkResult_Success ||
        dkQueueIsInErrorState(t29b_gpu.queue)) {
        t29b_gpu.faulted = true;
        t29b_gpu.quarantine = true;
        b04_sw_evidence("T29B_GPU_ERROR reason=fence_or_queue fallback=cpu");
        return T29B_GPU_ERROR;
    }
    t29b_gpu.pending = false;
    memcpy(after, dkMemBlockGetCpuAddr(t29b_gpu.mem[3]), bytes);
    return T29B_OK;
}

bool b04_t29b_gpu_quarantined(void) {
    return t29b_gpu.quarantine;
}

void b04_t29b_gpu_shutdown(void) {
    if (!t29b_gpu.tried || !t29b_gpu.opened) return;
    if (t29b_gpu.pending || t29b_gpu.faulted ||
        (t29b_gpu.queue && dkQueueIsInErrorState(t29b_gpu.queue))) {
        t29b_gpu.quarantine = true;
        return;
    }
    if (t29b_gpu.queue) dkQueueWaitIdle(t29b_gpu.queue);
    if (t29b_gpu.cb) dkCmdBufDestroy(t29b_gpu.cb);
    if (t29b_gpu.queue) dkQueueDestroy(t29b_gpu.queue);
    t29b_gpu.cb = NULL;
    t29b_gpu.queue = NULL;
    t29b_gpu.opened = false;
}
