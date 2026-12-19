#include "Sharpen.h"
#include "JC2FrameOverlay.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <new>

namespace graphics
{
namespace sharpen
{
using Microsoft::WRL::ComPtr;

// Contrast-adaptive sharpening after AMD FidelityFX CAS (MIT). Reads the 3x3 neighbourhood and sharpens less where
// local contrast is already high, so edges do not ring.
constexpr char kShaders[] = R"(
float4 VertexMain(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

Texture2D<float4> image : register(t0);

float4 PixelMain(float4 position : SV_Position) : SV_Target
{
    uint width, height;
    image.GetDimensions(width, height);
    int2 last = int2(width, height) - 1;
    int2 p = int2(position.xy);
#define AT(x, y) image.Load(int3(clamp(p + int2(x, y), 0, last), 0)).rgb
    float3 a = AT(-1, -1), b = AT(0, -1), c = AT(1, -1);
    float3 d = AT(-1, 0), f = AT(1, 0);
    float3 g = AT(-1, 1), h = AT(0, 1), i = AT(1, 1);
    float4 center = image.Load(int3(p, 0));
    float3 e = center.rgb;
    float3 low = min(min(min(d, e), min(f, b)), h);
    low += min(low, min(min(a, c), min(g, i)));
    float3 high = max(max(max(d, e), max(f, b)), h);
    high += max(high, max(max(a, c), max(g, i)));
    float3 amount = sqrt(saturate(min(low, 2.0 - high) / max(high, 1e-5)));
    float3 weight = amount * (-1.0 / lerp(8.0, 5.0, STRENGTH));
    return float4(saturate(((b + d + f + h) * weight + e) / (1.0 + 4.0 * weight)), center.a);
}
)";

struct Resources
{
    ComPtr<ID3D10Device> device;
    ComPtr<ID3D10VertexShader> vertex;
    ComPtr<ID3D10PixelShader> pixel;
    ComPtr<ID3D10RasterizerState> raster;
    ComPtr<ID3D10StateBlock> state;
    ComPtr<ID3D10Texture2D> copy;
    ComPtr<ID3D10ShaderResourceView> view;
    D3D10_TEXTURE2D_DESC copyDesc{};
};

Resources* resources{};
float strength{};
LogLine log{};
std::atomic<bool> failed{};
std::atomic<unsigned> frames{};

void Write(const char* message)
{
    if (log)
        log(message);
}

void Fail(const char* message)
{
    if (!failed.exchange(true))
        Write(message);
}

bool Compile(const char* entry, const char* profile, ID3DBlob** output)
{
    char value[16];
    std::snprintf(value, sizeof(value), "%.3f", strength);
    const D3D_SHADER_MACRO macros[] = {{"STRENGTH", value}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> errors;
    const auto result = D3DCompile(kShaders, sizeof(kShaders) - 1, "Sharpen", macros, nullptr, entry, profile,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, output, &errors);
    if (FAILED(result) && errors)
        Write(static_cast<const char*>(errors->GetBufferPointer()));
    return SUCCEEDED(result);
}

bool Initialize(Resources& next, ID3D10Device* device)
{
    ComPtr<ID3DBlob> vertexCode, pixelCode;
    D3D10_RASTERIZER_DESC raster{};
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D10_STATE_BLOCK_MASK mask{};
    if (!Compile("VertexMain", "vs_4_0", &vertexCode) || !Compile("PixelMain", "ps_4_0", &pixelCode) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.vertex)) ||
        FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), &next.pixel)) ||
        FAILED(device->CreateRasterizerState(&raster, &next.raster)) || FAILED(D3D10StateBlockMaskEnableAll(&mask)) ||
        FAILED(D3D10CreateStateBlock(device, &mask, &next.state)))
        return false;
    next.device = device;
    return true;
}

bool PrepareCopy(Resources& current, const D3D10_TEXTURE2D_DESC& back)
{
    auto& desc = current.copyDesc;
    if (current.copy && desc.Width == back.Width && desc.Height == back.Height && desc.Format == back.Format)
        return true;
    current.view.Reset();
    current.copy.Reset();
    desc = {};
    desc.Width = back.Width;
    desc.Height = back.Height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = back.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    char line[128];
    std::snprintf(line, sizeof(line), "Sharpening a %ux%u back buffer, format %d, %u samples.", back.Width, back.Height,
        static_cast<int>(back.Format), back.SampleDesc.Count);
    Write(line);
    if (FAILED(current.device->CreateTexture2D(&desc, nullptr, &current.copy)) ||
        FAILED(current.device->CreateShaderResourceView(current.copy.Get(), nullptr, &current.view)))
    {
        current.copy.Reset();
        current.view.Reset();
        return false;
    }
    return true;
}

void __cdecl DrawFrame(IDXGISwapChain* chain)
{
    if (failed)
        return;
    ComPtr<ID3D10Device> device;
    if (FAILED(chain->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(device.GetAddressOf()))) || !device)
        return Fail("Sharpening could not read the swap chain's D3D10 device. Sharpening is off.");
    if (!resources || resources->device.Get() != device.Get())
    {
        auto* next = new (std::nothrow) Resources;
        if (!next || !Initialize(*next, device.Get()))
        {
            delete next;
            return Fail("Sharpening could not create its shaders. Sharpening is off.");
        }
        delete resources;
        resources = next;
        Write("Sharpening shaders ready.");
    }
    auto& current = *resources;

    // Keep every back buffer reference inside Present so ResizeBuffers can replace the buffer.
    ComPtr<ID3D10Texture2D> back;
    ComPtr<ID3D10RenderTargetView> target;
    if (FAILED(chain->GetBuffer(0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(back.GetAddressOf()))))
        return Fail("Sharpening could not read the back buffer. Sharpening is off.");
    D3D10_TEXTURE2D_DESC backDesc{};
    back->GetDesc(&backDesc);
    if (!PrepareCopy(current, backDesc))
        return Fail("Sharpening could not copy the back buffer. Sharpening is off.");
    if (FAILED(device->CreateRenderTargetView(back.Get(), nullptr, &target)) || FAILED(current.state->Capture()))
        return Fail("Sharpening could not draw to the back buffer. Sharpening is off.");

    if (backDesc.SampleDesc.Count > 1)
        device->ResolveSubresource(current.copy.Get(), 0, back.Get(), 0, backDesc.Format);
    else
        device->CopyResource(current.copy.Get(), back.Get());

    D3D10_VIEWPORT viewport{0, 0, backDesc.Width, backDesc.Height, 0.0f, 1.0f};
    const auto rtv = target.Get();
    const auto srv = current.view.Get();
    ID3D10Buffer* const noBuffer{};
    const UINT noOffset{};
    device->OMSetRenderTargets(1, &rtv, nullptr);
    device->OMSetBlendState(nullptr, nullptr, ~0u);
    device->OMSetDepthStencilState(nullptr, 0);
    device->RSSetState(current.raster.Get());
    device->RSSetViewports(1, &viewport);
    device->SetPredication(nullptr, FALSE);
    device->SOSetTargets(1, &noBuffer, &noOffset);
    device->IASetInputLayout(nullptr);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(current.vertex.Get());
    device->GSSetShader(nullptr);
    device->PSSetShader(current.pixel.Get());
    device->PSSetShaderResources(0, 1, &srv);
    device->Draw(3, 0);
    ID3D10ShaderResourceView* const noView{};
    device->PSSetShaderResources(0, 1, &noView);
    const auto restored = current.state->Apply();
    current.state->ReleaseAllDeviceObjects();
    if (FAILED(restored))
        return Fail("Sharpening could not restore the game's device state. Sharpening is off.");
    if (frames.fetch_add(1) == 0)
        Write("Sharpened the first frame.");
}
}

bool InstallSharpening(float value, LogLine logLine)
{
    sharpen::strength = value;
    sharpen::log = logLine;
    const bool registered = jc2::RegisterFrameOverlay(&sharpen::DrawFrame);
    sharpen::Write(registered ? "Registered the sharpening pass with Asset Composition." :
                       "Could not register the sharpening pass. Asset Composition 0.10.0 or later must be loaded.");
    return registered;
}
}
