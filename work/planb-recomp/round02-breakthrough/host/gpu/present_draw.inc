static void pass(DkCmdBuf c, const Output *o, const DkImageView *target,
                 const DkShader *fs, uint32_t texture_id) {
    const DkShader *pair[] = { o->vs, fs };
    DkViewport vp = {0, 0, (float)o->out_w, (float)o->out_h, 0, 1};
    DkScissor sc = {0, 0, o->out_w, o->out_h};
    dkCmdBufBindRenderTarget(c, target, NULL);
    dkCmdBufSetViewports(c, 0, &vp, 1);
    dkCmdBufSetScissors(c, 0, &sc, 1);
    dkCmdBufBindShaders(c, DkStageFlag_GraphicsMask, pair, 2);
    dkCmdBufBindTexture(c, DkStage_Fragment, 0,
                        dkMakeTextureHandle(texture_id, 0));
    dkCmdBufDraw(c, DkPrimitive_Triangles, 3, 1, 0, 0);
}

// 已 acquire 的 back 仅来自 dkQueueAcquireImage(o->q, o->swap)。
// 进入前已检查配置、模块、槽位、队列健康和命令空间。k 是上传槽号。
static void record_present(Output *o, FrameSlot *s, unsigned k,
                           int back, ScaleMode mode) {
    DkCmdBuf c = s->cmd;
    dkCmdBufClear(c);          // 使用该命令内存的旧 fence 已完成
    DkRasterizerState rs;
    DkDepthStencilState ds;
    DkColorState cs;
    DkColorWriteState cw;
    DkMultisampleState ms;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    dkColorStateDefaults(&cs);
    dkColorWriteStateDefaults(&cw);
    dkMultisampleStateDefaults(&ms);
    dkCmdBufBindRasterizerState(c, &rs);
    dkCmdBufBindDepthStencilState(c, &ds);
    dkCmdBufBindColorState(c, &cs);
    dkCmdBufBindColorWriteState(c, &cw);
    dkCmdBufBindMultisampleState(c, &ms);
    dkCmdBufBindImageDescriptorSet(c, o->images, 9);
    dkCmdBufBindSamplerDescriptorSet(c, o->samplers, 1);
    DkCopyBuf src = {dkMemBlockGetGpuAddr(s->upload), 0, 0};
    DkImageRect rect = {0, 0, 0, s->wide ? 1280u : W, s->wide ? 720u : H, 1};
    dkCmdBufCopyBufferToImage(c, &src, s->wide ? &s->wide_view : &s->source, &rect, 0);
    dkCmdBufBarrier(c, DkBarrier_Full, DkInvalidateFlags_Image);
    if (s->wide) {
        pass(c, o, &o->color[back], o->linear, 6+k);
    } else if (mode == EASU_RCAS) {
        pass(c, o, &s->mid, o->easu, k);
        dkCmdBufBarrier(c, DkBarrier_Fragments, DkInvalidateFlags_Image);
        pass(c, o, &o->color[back], o->rcas, NSLOT + k);
    } else {
        const DkShader *fs = mode == EXACT ? o->exact :
                             mode == EASU ? o->easu : o->linear;
        pass(c, o, &o->color[back], fs, k);
    }
    readback_and_ui(c, o, s, back);
    if (s->gpu_direct) {
        dkQueueWaitFence(o->q, &s->compute_done);
    }
    dkQueueSubmitCommands(o->q, dkCmdBufFinishList(c));
    dkQueueSignalFence(o->q, &s->done, true);
    s->busy = true;
    s->submit_tick=armGetSystemTick();
    {
        uint64_t t_pres = m15_enabled() ? armGetSystemTick() : 0u;
        dkQueuePresentImage(o->q, o->swap, back);
        s->present_tick=armGetSystemTick();
        if (t_pres != 0u) {
            m15_phase_accum(M15_PH_GPU_PRESENT,
                            s->present_tick-t_pres, 1u);
        }
    }
}
