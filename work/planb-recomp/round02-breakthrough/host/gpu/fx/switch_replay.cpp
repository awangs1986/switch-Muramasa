// Standalone no-window arithmetic test. No title assets, settings or save data.
#include <switch.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#include "vectors.inc"
#include "fx_shadow.h"
#include "module.inc"

static void note(const char *msg) {
    svcOutputDebugString(msg,strlen(msg));
}
static DkDevice dev;
static DkMemBlock allocBlock(U bytes,U flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m,dev,(bytes+4095u)&~4095u);
    m.flags=flags|DkMemBlockFlags_GpuCached;
    DkMemBlock b=dkMemBlockCreate(&m);
    check(b!=nullptr,"memory");
    return b;
}
int main(){
    note("FXPACK start\n");
    guards();
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dev=dkDeviceCreate(&dm);
    check(dev!=nullptr,"device");
    DkMemBlock code=allocBlock(sizeof(module)+DK_SHADER_CODE_UNUSABLE_SIZE,
        DkMemBlockFlags_Code|DkMemBlockFlags_CpuUncached);
    memcpy(dkMemBlockGetCpuAddr(code),module,sizeof(module));
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm,code,0);
    DkShader shader;
    dkShaderInitialize(&shader,&sm);
    check(dkShaderIsValid(&shader),"shader");
    FxShadow gpu{};
    gpu.shader=&shader;
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm,dev);
    qm.flags=DkQueueFlags_Compute|DkQueueFlags_MediumPrio;
    gpu.queue=dkQueueCreate(&qm);
    check(gpu.queue!=nullptr,"queue");
    DkCmdBufMaker bm;
    dkCmdBufMakerDefaults(&bm,dev);
    gpu.cb=dkCmdBufCreate(&bm);
    check(gpu.cb!=nullptr,"command buffer");
    auto storage=allocBlock(65536,DkMemBlockFlags_CpuUncached);
    dkCmdBufAddMemory(gpu.cb,storage,0,65536);
    gpu.mem[0]=allocBlock(sizeof(Batch),DkMemBlockFlags_CpuCached);
    gpu.mem[1]=allocBlock(FX_WORDS*4,DkMemBlockFlags_CpuCached);
    gpu.mem[2]=allocBlock(N*4,DkMemBlockFlags_CpuCached);
    gpu.mem[3]=allocBlock(N*4,DkMemBlockFlags_CpuUncached);
    unsigned done=0;
    char msg[160];
    vectors([&](const FxBuilder &f,const vector<U> &base,const vector<U> &expected,const char *tag){
        U bad=UINT32_MAX;
        auto status=fx_compare(&gpu,&f,base.data(),expected.data(),&bad);
        if(status!=FX_IDENTICAL) {
            snprintf(msg,sizeof(msg),"FXPACK FAIL case=%s status=%u byte=%u\n",tag,unsigned(status),bad);
            note(msg);exit(3);
        }
        ++done;
        snprintf(msg,sizeof(msg),"FXPACK OK %u %s\n",done,tag);
        note(msg);
    });
    dkQueueWaitIdle(gpu.queue);
    dkCmdBufDestroy(gpu.cb);
    dkQueueDestroy(gpu.queue);
    dkMemBlockDestroy(storage);
    for (auto b:gpu.mem) dkMemBlockDestroy(b);
    dkMemBlockDestroy(code);
    dkDeviceDestroy(dev);
    snprintf(msg,sizeof(msg),"FXPACK PASS cases=%u bytes=%u bad_bytes=0\n",done,done*N*4u);
    note(msg);
    return 0;
}
