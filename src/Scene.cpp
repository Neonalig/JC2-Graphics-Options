#include "Scene.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <new>

namespace graphics
{
namespace scene
{
using Microsoft::WRL::ComPtr;

constexpr DWORD kGameSwapChain = 0xFD9C70;  // JustCause2.exe RVA of the global IDXGISwapChain pointer.
constexpr DWORD kGameDevice = 0xFD9C74;     // JustCause2.exe RVA of the global ID3D10Device pointer.
// CGuiPass vtable 0xF21EE4, slot 15 (Render). CRenderEngine::RenderFrame binds the back buffer, then runs the GUI
// pass map, whose only pass is CGuiPass at priority -300.
constexpr DWORD kGuiPassRender = 0xB21F20;
// CRenderEngine vtable 0xF22B84, slot 11. The frame function calls it only when a 3D scene renders.
constexpr DWORD kEngineScenePasses = 0xB22BB0;

// FXAA after Timothy Lottes' FXAA 3.11 quality algorithm. CAS after AMD FidelityFX CAS (MIT): reads the 3x3
// neighbourhood and sharpens less where local contrast is already high, so edges do not ring.
constexpr char kShaders[] = R"(
float4 VertexMain(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

Texture2D<float4> image : register(t0);
SamplerState linearClamp : register(s0);

float4 SharpenMain(float4 position : SV_Position) : SV_Target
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

float Luma(float3 color)
{
    return dot(color, float3(0.299, 0.587, 0.114));
}

float LumaAt(float2 uv)
{
    return Luma(image.SampleLevel(linearClamp, uv, 0).rgb);
}

#if FXAA_HIGH
#define FXAA_STEPS 12
static const float kSteps[FXAA_STEPS] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0};
#define FXAA_THRESHOLD 0.125
#define FXAA_THRESHOLD_MIN 0.0625
#define FXAA_SUBPIXEL 0.75
#else
#define FXAA_STEPS 5
static const float kSteps[FXAA_STEPS] = {1.0, 1.5, 2.0, 4.0, 12.0};
#define FXAA_THRESHOLD 0.166
#define FXAA_THRESHOLD_MIN 0.0833
#define FXAA_SUBPIXEL 0.5
#endif

float4 FxaaMain(float4 position : SV_Position) : SV_Target
{
    uint width, height;
    image.GetDimensions(width, height);
    float2 texel = 1.0 / float2(width, height);
    float2 uv = position.xy * texel;
    float4 center = image.SampleLevel(linearClamp, uv, 0);
    float lumaM = Luma(center.rgb);
    float lumaN = Luma(image.SampleLevel(linearClamp, uv, 0, int2(0, -1)).rgb);
    float lumaS = Luma(image.SampleLevel(linearClamp, uv, 0, int2(0, 1)).rgb);
    float lumaW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, 0)).rgb);
    float lumaE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, 0)).rgb);
    float highest = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float lowest = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float range = highest - lowest;
    if (range < max(FXAA_THRESHOLD_MIN, highest * FXAA_THRESHOLD))
        return center;

    float lumaNW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, -1)).rgb);
    float lumaNE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, -1)).rgb);
    float lumaSW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, 1)).rgb);
    float lumaSE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, 1)).rgb);

    float average = (2.0 * (lumaN + lumaS + lumaW + lumaE) + lumaNW + lumaNE + lumaSW + lumaSE) / 12.0;
    float subpixel = smoothstep(0.0, 1.0, saturate(abs(average - lumaM) / range));
    subpixel = subpixel * subpixel * FXAA_SUBPIXEL;

    float horizontal = abs(lumaNW + lumaNE - 2.0 * lumaN) + 2.0 * abs(lumaW + lumaE - 2.0 * lumaM) +
                       abs(lumaSW + lumaSE - 2.0 * lumaS);
    float vertical = abs(lumaNW + lumaSW - 2.0 * lumaW) + 2.0 * abs(lumaN + lumaS - 2.0 * lumaM) +
                     abs(lumaNE + lumaSE - 2.0 * lumaE);
    bool isHorizontal = horizontal >= vertical;

    float luma1 = isHorizontal ? lumaN : lumaW;
    float luma2 = isHorizontal ? lumaS : lumaE;
    float gradient1 = abs(luma1 - lumaM);
    float gradient2 = abs(luma2 - lumaM);
    float stepLength = isHorizontal ? texel.y : texel.x;
    float lumaLocal, gradient;
    if (gradient1 >= gradient2)
    {
        stepLength = -stepLength;
        lumaLocal = 0.5 * (luma1 + lumaM);
        gradient = 0.25 * gradient1;
    }
    else
    {
        lumaLocal = 0.5 * (luma2 + lumaM);
        gradient = 0.25 * gradient2;
    }

    float2 edge = uv;
    if (isHorizontal)
        edge.y += 0.5 * stepLength;
    else
        edge.x += 0.5 * stepLength;
    float2 along = isHorizontal ? float2(texel.x, 0) : float2(0, texel.y);
    float2 uv1 = edge - along, uv2 = edge + along;
    float end1 = LumaAt(uv1) - lumaLocal, end2 = LumaAt(uv2) - lumaLocal;
    bool done1 = abs(end1) >= gradient, done2 = abs(end2) >= gradient;
    [loop]
    for (int i = 1; i < FXAA_STEPS && !(done1 && done2); ++i)
    {
        if (!done1)
        {
            uv1 -= along * kSteps[i];
            end1 = LumaAt(uv1) - lumaLocal;
            done1 = abs(end1) >= gradient;
        }
        if (!done2)
        {
            uv2 += along * kSteps[i];
            end2 = LumaAt(uv2) - lumaLocal;
            done2 = abs(end2) >= gradient;
        }
    }

    float distance1 = isHorizontal ? uv.x - uv1.x : uv.y - uv1.y;
    float distance2 = isHorizontal ? uv2.x - uv.x : uv2.y - uv.y;
    bool nearer1 = distance1 < distance2;
    float offset = 0.5 - min(distance1, distance2) / (distance1 + distance2);
    bool centerDarker = lumaM < lumaLocal;
    bool matches = ((nearer1 ? end1 : end2) < 0.0) != centerDarker;
    offset = max(matches ? offset : 0.0, subpixel);

    float2 result = uv;
    if (isHorizontal)
        result.y += offset * stepLength;
    else
        result.x += offset * stepLength;
    return float4(image.SampleLevel(linearClamp, result, 0).rgb, center.a);
}
)";

struct Resources
{
    ComPtr<ID3D10Device> device;
    ComPtr<ID3D10VertexShader> vertex;
    ComPtr<ID3D10PixelShader> fxaa;
    ComPtr<ID3D10PixelShader> sharpen;
    ComPtr<ID3D10RasterizerState> raster;
    ComPtr<ID3D10SamplerState> sampler;
    ComPtr<ID3D10StateBlock> state;
    ComPtr<ID3D10Texture2D> copy;
    ComPtr<ID3D10ShaderResourceView> view;
    D3D10_TEXTURE2D_DESC copyDesc{};
};

SceneFilters filters{};
Resources* resources{};
LogLine log{};
BYTE* gameImage{};
std::atomic<bool> failed{};
std::atomic<bool> sceneRendered{};
std::atomic<unsigned> frames{};

using RenderFn = void(__thiscall*)(void* self);
RenderFn guiRender{};
RenderFn scenePasses{};

void Write(const char* message)
{
    if (log)
        log(message);
}

bool Fail(const char* message)
{
    if (!failed.exchange(true))
        Write(message);
    return false;
}

bool Compile(const char* entry, const char* profile, const D3D_SHADER_MACRO* macros, ID3DBlob** output)
{
    ComPtr<ID3DBlob> errors;
    const auto result = D3DCompile(kShaders, sizeof(kShaders) - 1, "Scene", macros, nullptr, entry, profile,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, output, &errors);
    if (FAILED(result) && errors)
        Write(static_cast<const char*>(errors->GetBufferPointer()));
    return SUCCEEDED(result);
}

bool CreatePixel(ID3D10Device* device, const char* entry, const D3D_SHADER_MACRO* macros, ID3D10PixelShader** shader)
{
    ComPtr<ID3DBlob> code;
    return Compile(entry, "ps_4_0", macros, &code) &&
        SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), shader));
}

bool Initialize(Resources& next, ID3D10Device* device)
{
    char strength[16];
    std::snprintf(strength, sizeof(strength), "%.3f", filters.sharpening);
    const D3D_SHADER_MACRO macros[] = {{"STRENGTH", strength}, {"FXAA_HIGH", filters.antiAliasing > 1 ? "1" : "0"},
        {nullptr, nullptr}};
    ComPtr<ID3DBlob> vertexCode;
    D3D10_RASTERIZER_DESC raster{};
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D10_SAMPLER_DESC sampler{};
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    D3D10_STATE_BLOCK_MASK mask{};
    if (!Compile("VertexMain", "vs_4_0", macros, &vertexCode) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.vertex)) ||
        (filters.antiAliasing > 0 && !CreatePixel(device, "FxaaMain", macros, &next.fxaa)) ||
        (filters.sharpening > 0.0f && !CreatePixel(device, "SharpenMain", macros, &next.sharpen)) ||
        FAILED(device->CreateRasterizerState(&raster, &next.raster)) ||
        FAILED(device->CreateSamplerState(&sampler, &next.sampler)) || FAILED(D3D10StateBlockMaskEnableAll(&mask)) ||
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
    std::snprintf(line, sizeof(line), "Filtering a %ux%u back buffer before the HUD, format %d, %u samples.", back.Width,
        back.Height, static_cast<int>(back.Format), back.SampleDesc.Count);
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

void Apply(Resources& current, ID3D10PixelShader* shader, ID3D10Texture2D* back, const D3D10_TEXTURE2D_DESC& backDesc)
{
    auto* device = current.device.Get();
    if (backDesc.SampleDesc.Count > 1)
        device->ResolveSubresource(current.copy.Get(), 0, back, 0, backDesc.Format);
    else
        device->CopyResource(current.copy.Get(), back);
    const auto srv = current.view.Get();
    device->PSSetShader(shader);
    device->PSSetShaderResources(0, 1, &srv);
    device->Draw(3, 0);
    ID3D10ShaderResourceView* const noView{};
    device->PSSetShaderResources(0, 1, &noView);
}
}

bool scene::Draw(ID3D10Device* device, IDXGISwapChain* chain)
{
    if (failed)
        return false;
    if (!resources || resources->device.Get() != device)
    {
        auto* next = new (std::nothrow) Resources;
        if (!next || !Initialize(*next, device))
        {
            delete next;
            return Fail("Could not create the scene filter shaders. Scene filters are off.");
        }
        delete resources;
        resources = next;
        Write("Scene filter shaders ready.");
    }
    auto& current = *resources;

    // Keep every back buffer reference inside the frame so ResizeBuffers can replace the buffer.
    ComPtr<ID3D10Texture2D> back;
    ComPtr<ID3D10RenderTargetView> target;
    if (FAILED(chain->GetBuffer(0, __uuidof(ID3D10Texture2D), reinterpret_cast<void**>(back.GetAddressOf()))))
        return Fail("Could not read the back buffer. Scene filters are off.");
    D3D10_TEXTURE2D_DESC backDesc{};
    back->GetDesc(&backDesc);
    if (!PrepareCopy(current, backDesc))
        return Fail("Could not copy the back buffer. Scene filters are off.");
    if (FAILED(device->CreateRenderTargetView(back.Get(), nullptr, &target)) || FAILED(current.state->Capture()))
        return Fail("Could not draw to the back buffer. Scene filters are off.");

    D3D10_VIEWPORT viewport{0, 0, backDesc.Width, backDesc.Height, 0.0f, 1.0f};
    const auto rtv = target.Get();
    const auto sampler = current.sampler.Get();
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
    device->PSSetSamplers(0, 1, &sampler);
    if (current.fxaa)
        Apply(current, current.fxaa.Get(), back.Get(), backDesc);
    if (current.sharpen)
        Apply(current, current.sharpen.Get(), back.Get(), backDesc);
    const auto restored = current.state->Apply();
    current.state->ReleaseAllDeviceObjects();
    if (FAILED(restored))
        return Fail("Could not restore the game's device state. Scene filters are off.");
    if (frames.fetch_add(1) == 0)
        Write("Filtered the first 3D frame before the HUD.");
    return true;
}

namespace scene
{
void __fastcall ScenePasses(void* engine, void*)
{
    scenePasses(engine);
    sceneRendered.store(true, std::memory_order_relaxed);
}

void __fastcall GuiRender(void* pass, void*)
{
    if (sceneRendered.exchange(false, std::memory_order_relaxed))
    {
        auto* device = *reinterpret_cast<ID3D10Device**>(gameImage + kGameDevice);
        auto* chain = *reinterpret_cast<IDXGISwapChain**>(gameImage + kGameSwapChain);
        if (device && chain)
            Draw(device, chain);
    }
    guiRender(pass);
}

template<class Function>
bool HookSlot(DWORD rva, void* hook, Function& original, const char* name)
{
    auto** slot = reinterpret_cast<void**>(gameImage + rva);
    DWORD previous{};
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous))
        return false;
    // Publish the original before the slot points at the hook. Another plugin's hook in the slot is chained.
    original = reinterpret_cast<Function>(*slot);
    InterlockedExchangePointer(slot, hook);
    DWORD unused{};
    VirtualProtect(slot, sizeof(*slot), previous, &unused);
    char line[128];
    std::snprintf(line, sizeof(line), "Hooked %s, previously 0x%p.", name, reinterpret_cast<void*>(original));
    Write(line);
    return true;
}
}

bool InstallSceneFilters(BYTE* image, const SceneFilters& options, LogLine logLine)
{
    scene::filters = options;
    scene::log = logLine;
    scene::gameImage = image;
    return scene::HookSlot(scene::kEngineScenePasses, reinterpret_cast<void*>(&scene::ScenePasses), scene::scenePasses,
               "the scene passes") &&
        scene::HookSlot(scene::kGuiPassRender, reinterpret_cast<void*>(&scene::GuiRender), scene::guiRender,
            "the HUD pass");
}
}
