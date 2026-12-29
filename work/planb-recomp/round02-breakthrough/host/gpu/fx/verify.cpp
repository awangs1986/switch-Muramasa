// Windows headless D3D11 differential test. No window, DXGI swap chain or game runtime.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <algorithm>
using Microsoft::WRL::ComPtr;
#include "vectors.inc"
#define DX(expr) do {HRESULT hr_=(expr); if(FAILED(hr_)){fprintf(stderr,"DX %08lx: %s\n",(unsigned long)hr_,#expr);exit(2);}}while(0)
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"dxgi.lib")
int main(){
    guards();
    ComPtr<IDXGIFactory1> fac;
    DX(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    for(UINT i=0;;++i){
        HRESULT hr=fac->EnumAdapters1(i,adapter.ReleaseAndGetAddressOf());
        if(hr==DXGI_ERROR_NOT_FOUND) break;
        DX(hr); DX(adapter->GetDesc1(&desc));
        if(!(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId==0x10de) break;
        adapter.Reset();
    }
    check(adapter.Get()!=nullptr,"no NVIDIA hardware adapter");
    printf("adapter=%ls\n",desc.Description);
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    DX(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&dev,&fl,&ctx));
    check(fl>=D3D_FEATURE_LEVEL_11_0,"cs_5_0 unavailable");
    ComPtr<ID3DBlob> code,msg;
    HRESULT compiled=D3DCompileFromFile(L"effects.hlsl",nullptr,nullptr,"main","cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&msg);
    if(msg) fprintf(stderr,"%s",(const char*)msg->GetBufferPointer());
    DX(compiled);
    ComPtr<ID3D11ComputeShader> kernel;
    DX(dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&kernel));
    ctx->CSSetShader(kernel.Get(),nullptr,0);
    ComPtr<ID3D11Buffer> buf[5];
    ComPtr<ID3D11ShaderResourceView> read[3];
    ComPtr<ID3D11UnorderedAccessView> write;
    for(int i=0;i<5;++i){
        D3D11_BUFFER_DESC d{};
        d.ByteWidth=i==0?UINT(sizeof(Batch)):((i==1?FX_WORDS:N)*4);
        d.Usage=i==4?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT;
        d.BindFlags=i==4?0:(i==3?D3D11_BIND_UNORDERED_ACCESS:D3D11_BIND_SHADER_RESOURCE);
        d.CPUAccessFlags=i==4?D3D11_CPU_ACCESS_READ:0;
        d.MiscFlags=i==4?0:D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride=i==4?0:4;
        DX(dev->CreateBuffer(&d,nullptr,&buf[i]));
        if(i<3) DX(dev->CreateShaderResourceView(buf[i].Get(),nullptr,&read[i]));
        if(i==3) DX(dev->CreateUnorderedAccessView(buf[i].Get(),nullptr,&write));
    }
    ID3D11ShaderResourceView *views[]={read[0].Get(),read[1].Get(),read[2].Get()};
    ctx->CSSetShaderResources(0,3,views);
    ctx->CSSetUnorderedAccessViews(0,1,write.GetAddressOf(),nullptr);


    vectors([&](const FxBuilder &f,const vector<U> &before,const vector<U> &ref,const char *tag){
        ctx->UpdateSubresource(buf[0].Get(),0,nullptr,f.batch,0,0);
        D3D11_BOX used={0,0,0,4*f.used,1,1};
        ctx->UpdateSubresource(buf[1].Get(),0,&used,f.pool,0,0);
        ctx->UpdateSubresource(buf[2].Get(),0,nullptr,before.data(),0,0);
        ctx->Dispatch(W/16,H/8,1);
        ctx->CopyResource(buf[4].Get(),buf[3].Get());
        D3D11_MAPPED_SUBRESOURCE data{};
        DX(ctx->Map(buf[4].Get(),0,D3D11_MAP_READ,0,&data));
        const uint8_t *gpu=(const uint8_t*)data.pData,*expected=(const uint8_t*)ref.data();
        if(memcmp(gpu,expected,N*4)){
            for(U i=0;i<N*4;++i) if(gpu[i]!=expected[i]){
                fprintf(stderr,"DIFF tag=%s x=%u y=%u lane=%u cpu=%u gpu=%u\n",
                        tag,(i/4)%W,i/(4*W),i%4,expected[i],gpu[i]);break;
            }
            exit(3);
        }
        ctx->Unmap(buf[4].Get(),0);
        printf("ok=%s layers=%u\n",tag,f.batch->layers);
    });
    DX(dev->GetDeviceRemovedReason());
    return 0;
}
