// Optional headless desktop D3D11 differential test for the T29-B shader.
// No window, swapchain, game runtime, input or emulator is created/used.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <fstream>
#include <string>
#include <iterator>
using Microsoft::WRL::ComPtr;
#include "t29b_add.h"

#define DX(expr) do { HRESULT hr_=(expr); if(FAILED(hr_)){ \
    std::fprintf(stderr,"DX %08lx: %s\n",(unsigned long)hr_,#expr); return 2; } } while(0)
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"dxgi.lib")

static uint32_t rng_state = 0x29b2026u;
static uint32_t rnd() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

int main() {
    ComPtr<IDXGIFactory1> fac;
    DX(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    bool found = false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> cur;
        HRESULT hr = fac->EnumAdapters1(i, cur.GetAddressOf());
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        DX(hr);
        DXGI_ADAPTER_DESC1 d{};
        DX(cur->GetDesc1(&d));
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            adapter = cur; desc = d; found = true; break;
        }
    }
    if (!found) {
        std::printf("T29B_GPU_SKIP reason=no_hardware_adapter\n");
        return 2;
    }
    std::printf("adapter=%ls\n", desc.Description);
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    DX(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                         nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx));
    if (fl < D3D_FEATURE_LEVEL_11_0) {
        std::printf("T29B_GPU_SKIP reason=feature_level\n");
        return 2;
    }
    ComPtr<ID3DBlob> code, msg;
    HRESULT compiled = D3DCompileFromFile(L"t29b_add.hlsl", nullptr, nullptr,
        "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS |
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &msg);
    if (msg) std::fprintf(stderr, "%s", (const char *)msg->GetBufferPointer());
    DX(compiled);
    ComPtr<ID3D11ComputeShader> kernel;
    DX(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                nullptr, &kernel));
    ctx->CSSetShader(kernel.Get(), nullptr, 0);

    ComPtr<ID3D11Buffer> buf[5];
    ComPtr<ID3D11ShaderResourceView> read[3];
    ComPtr<ID3D11UnorderedAccessView> write;
    const UINT sizes[5] = {32u, T29B_MAX_BYTES, T29B_MAX_BYTES,
                           T29B_MAX_BYTES, T29B_MAX_BYTES};
    for (int i = 0; i < 5; ++i) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = sizes[i];
        d.Usage = i == 4 ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
        d.BindFlags = i == 4 ? 0u : (i == 3 ? D3D11_BIND_UNORDERED_ACCESS
                                            : D3D11_BIND_SHADER_RESOURCE);
        d.CPUAccessFlags = i == 4 ? D3D11_CPU_ACCESS_READ : 0u;
        d.MiscFlags = i == 4 ? 0u : D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = i == 4 ? 0u : 4u;
        DX(dev->CreateBuffer(&d, nullptr, &buf[i]));
        if (i < 3) DX(dev->CreateShaderResourceView(buf[i].Get(), nullptr, &read[i]));
        if (i == 3) DX(dev->CreateUnorderedAccessView(buf[i].Get(), nullptr, &write));
    }
    ID3D11ShaderResourceView *views[] = {read[0].Get(), read[1].Get(), read[2].Get()};
    ctx->CSSetShaderResources(0, 3, views);
    ctx->CSSetUnorderedAccessViews(0, 1, write.GetAddressOf(), nullptr);

    uint64_t cases = 0, bytes_total = 0;
    unsigned bad = 0, rejected = 0, neg_detected = 0;
    uint32_t cmd_data[8], src_data[T29B_MAX_WORDS], before[T29B_MAX_WORDS];
    uint32_t expected[T29B_MAX_WORDS];
    std::memset(src_data, 0, sizeof(src_data));
    for (unsigned round = 0; round < 3000u && !bad; ++round) {
        unsigned kind = round % 3u;
        const uint32_t lens[] = {1, 2, 3, 7, 15, 16, 32, 63, 64, 127, 255, 512, 1024};
        uint32_t words = lens[(round / 3u) % (sizeof(lens) / sizeof(lens[0]))];
        uint64_t fixed = (uint64_t(rnd()) << 32) | rnd();
        uint32_t phase = 0, step = 0;
        for (uint32_t i = 0; i < words; ++i) before[i] = rnd();
        if (kind == 2u) {
            for (uint32_t i = 0; i < words; ++i) src_data[i] = rnd();
        } else if (kind == 1u) {
            for (uint32_t i = 0; i < 24u; ++i) src_data[i] = rnd();
            uint32_t span = std::min<uint32_t>(words, 8u) * 65536u;
            step = (round % 5u == 0u) ? 0u :
                   (round % 5u == 1u) ? 0xffff0000u :
                   (round % 5u == 2u) ? 0x0000eb3eu :
                   (round % 5u == 3u) ? 0x00017fffu : 0xffff8001u;
            phase = ((round % 4u) << 16) + (rnd() & 0xffffu);
            int64_t end = int64_t(phase) + int64_t(int32_t(step)) * int64_t(words - 1u);
            if (end < 0 || end > int64_t(span)) {
                uint32_t abs_step = std::min<uint32_t>(65536u,
                    span / (words > 1u ? words - 1u : 1u));
                if (round & 1u) { step = uint32_t(-int32_t(abs_step)); phase = span; }
                else { step = abs_step; phase = 0; }
            }
        }
        T29bCmd c{};
        c.words = words;
        if (kind == 0u) { c.mode = T29B_CMD_SOLID; c.color0 = uint32_t(fixed); c.color1 = uint32_t(fixed >> 32); }
        else if (kind == 1u) { c.mode = T29B_CMD_PAGE; c.phase = phase; c.step = step; }
        else c.mode = T29B_CMD_LINEAR;
        if (!t29b_cmd_valid(&c, 1024u, src_data, before)) { ++rejected; continue; }
        std::memcpy(cmd_data, &c, sizeof(cmd_data));
        t29b_ref_add(&c, src_data, before, expected);

        D3D11_BOX cb = {0, 0, 0, 32u, 1, 1};
        ctx->UpdateSubresource(buf[0].Get(), 0, nullptr, cmd_data, 0, 0);
        ctx->UpdateSubresource(buf[1].Get(), 0, nullptr, src_data, 0, 0);
        D3D11_BOX used = {0, 0, 0, words * 4u, 1, 1};
        ctx->UpdateSubresource(buf[2].Get(), 0, &used, before, 0, 0);
        ctx->Dispatch((words + 63u) / 64u, 1, 1);
        ctx->CopyResource(buf[4].Get(), buf[3].Get());
        D3D11_MAPPED_SUBRESOURCE data{};
        DX(ctx->Map(buf[4].Get(), 0, D3D11_MAP_READ, 0, &data));
        const uint8_t *gpu = (const uint8_t *)data.pData;
        const uint8_t *cpu = (const uint8_t *)expected;
        if (std::memcmp(gpu, cpu, words * 4u) != 0) {
            uint32_t i = 0;
            while (i < words * 4u && gpu[i] == cpu[i]) ++i;
            std::fprintf(stderr, "T29B_GPU_FAIL case=%llu kind=%u words=%u byte=%u cpu=%u gpu=%u\n",
                         (unsigned long long)cases, kind, words, i,
                         unsigned(cpu[i]), unsigned(gpu[i]));
            bad = 1;
        }
        ctx->Unmap(buf[4].Get(), 0);
        ++cases;
        bytes_total += uint64_t(words) * 4u;
    }
    // Negative control: a shader that clamps alpha to 254 instead of 255 must
    // be caught on a zero-alpha destination with a 0xffffffff solid source.
    {
        std::ifstream in("t29b_add.hlsl", std::ios::binary);
        std::string src((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
        const std::string good = "V4 res = min(d + v, V4(255u, 255u, 255u, 255u));";
        const std::string wrong = "V4 res = min(d + v, V4(255u, 255u, 255u, 254u));";
        size_t pos = src.find(good);
        if (pos == std::string::npos) { ++bad; goto gpu_done; }
        src.replace(pos, good.size(), wrong);
        ComPtr<ID3DBlob> ncode, nmsg;
        HRESULT nc = D3DCompile(src.data(), src.size(), "t29b_neg", nullptr,
            nullptr, "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS |
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ncode, &nmsg);
        if (nmsg) std::fprintf(stderr, "%s", (const char *)nmsg->GetBufferPointer());
        DX(nc);
        ComPtr<ID3D11ComputeShader> nkernel;
        DX(dev->CreateComputeShader(ncode->GetBufferPointer(), ncode->GetBufferSize(),
                                    nullptr, &nkernel));
        T29bCmd ncmd{};
        ncmd.mode = T29B_CMD_SOLID; ncmd.words = 1;
        ncmd.color0 = 0xffffffffu; ncmd.color1 = 0xffffffffu;
        uint32_t ncmd_data[8] = {}, nbefore[1] = {0x00000000u};
        std::memcpy(ncmd_data, &ncmd, sizeof(ncmd_data));
        ctx->UpdateSubresource(buf[0].Get(), 0, nullptr, ncmd_data, 0, 0);
        ctx->UpdateSubresource(buf[1].Get(), 0, nullptr, src_data, 0, 0);
        D3D11_BOX one = {0, 0, 0, 4u, 1, 1};
        ctx->UpdateSubresource(buf[2].Get(), 0, &one, nbefore, 0, 0);
        ctx->CSSetShader(nkernel.Get(), nullptr, 0);
        ctx->Dispatch(1, 1, 1);
        ctx->CopyResource(buf[4].Get(), buf[3].Get());
        D3D11_MAPPED_SUBRESOURCE nd{};
        DX(ctx->Map(buf[4].Get(), 0, D3D11_MAP_READ, 0, &nd));
        const uint8_t *ng = (const uint8_t *)nd.pData;
        if (ng[3] != 255u) ++neg_detected;
        ctx->Unmap(buf[4].Get(), 0);
    }
gpu_done:
    DX(dev->GetDeviceRemovedReason());
    std::printf("T29B_GPU_%s cases=%llu bytes=%llu bad=%u rejected=%u neg_detected=%u\n",
                bad ? "FAIL" : "PASS", (unsigned long long)cases,
                (unsigned long long)bytes_total, bad, rejected, neg_detected);
    return (bad || !neg_detected) ? 1 : 0;
}
