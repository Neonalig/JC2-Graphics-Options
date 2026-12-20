#include "Shaders.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace graphics
{
namespace shaders
{
using Microsoft::WRL::ComPtr;

// ID3D10Device1 vtable indices.
constexpr unsigned kTableSlots = 101;
constexpr unsigned kPSSetShader = 5, kOMSetRenderTargets = 24, kCreateVertexShader = 79,
                   kCreatePixelShader = 82;
constexpr unsigned kThunkBytes = 8;
constexpr UINT kDepthSlot = 15;

/// <summary>DXBC checksum, bytes 4 to 19 of a shader blob.</summary>
struct Checksum
{
    std::uint8_t bytes[16];
};

// Stock shaders, named by the DXBC checksum a frame capture files them under.
// Additive light glow sprites: texture times colour, fogged. Writes no depth and tests against the scene depth.
Checksum glowShader{{0x75, 0xa9, 0x10, 0x34, 0x12, 0x77, 0x00, 0x84, 0xe6, 0x39, 0x89, 0xbf, 0xdd, 0x84, 0xe9, 0xd8}};
// Writes linear view depth from sample 0 of the MSAA depth buffer into an R32_FLOAT target.
Checksum linearDepthShader{{0x90, 0x8b, 0x5a, 0xbc, 0x99, 0xc4, 0x82, 0x28, 0xd3, 0x12, 0x8c, 0x37, 0xcd, 0xd7, 0xb4, 0x90}};

// Camera-facing light glow quads. Builds the stock quad and fog, then pulls the quad towards the camera by its radius
// without changing its screen size, so geometry within the radius in front of the light fades it instead of cutting it.
Checksum glowVertexShader{{0x31, 0x9c, 0x90, 0x73, 0x18, 0x83, 0x59, 0xa0, 0x58, 0xb1, 0xa6, 0x02, 0xb9, 0x0a, 0x23, 0x28}};

constexpr char kGlowSource[] = R"(
cbuffer Globals : register(b0) { float4 globals[14]; };
cbuffer Instance : register(b1) { float4 world[5]; };
cbuffer Billboard : register(b2) { float4 axes[2]; };
Texture2D image : register(t0);
SamplerState imageSampler : register(s0);
Texture2D<float> sceneDepth : register(t15);

struct Glow
{
    float4 position : SV_Position;
    float3 texcoord : TEXCOORD0;
    float4 color : COLOR0;
    float radius : TEXCOORD1;
};

Glow VertexMain(float3 position : POSITION, float4 texcoord : TEXCOORD0, float4 color : COLOR0)
{
    float size = length(world[0].xyz) * texcoord.z * 32.0;
    float2 corner = texcoord.xy - 0.5;
    float3 p = position.x * world[0].xyz + position.y * world[1].xyz + position.z * world[2].xyz + world[3].xyz;
    p -= axes[0].xyz * size * corner.x + axes[1].xyz * size * corner.y;
    float4 clip = p.x * globals[0] + p.y * globals[1] + p.z * globals[2] + globals[3];
    float height = 1.0 - min(p.y * globals[13].z - globals[13].x, globals[13].y);
    float range = clip.w - clip.z;
    Glow glow;
    glow.texcoord = float3(texcoord.xy, range * globals[12].z + saturate(range * globals[13].w) * height - globals[12].x);
    glow.color = color * world[4];
    glow.radius = 0.5 * size;
    // Clip z is a * w + b for a perspective projection. Scaling x, y and w keeps the screen position.
    float3 zColumn = float3(globals[0].z, globals[1].z, globals[2].z);
    float3 wColumn = float3(globals[0].w, globals[1].w, globals[2].w);
    float a = dot(zColumn, wColumn) / max(dot(wColumn, wColumn), 1e-12);
    float b = globals[3].z - a * globals[3].w;
    float scale = (clip.w - min(glow.radius, 0.5 * clip.w)) / clip.w;
    glow.position = float4(clip.xy * scale, (clip.z - b) * scale + b, clip.w * scale);
    return glow;
}

float4 PixelMain(Glow glow) : SV_Target
{
    float3 fog = lerp(globals[13].xyz, 1.0, min(exp(-glow.texcoord.z), 1.0));
    float4 texel = image.Sample(imageSampler, glow.texcoord.xy);
    float4 result = float4(fog * glow.color.rgb * texel.rgb * glow.color.a, texel.r * glow.color.a * texel.a * 0.25);
    // Depth 0 means no scene depth is bound: keep the stock look.
    float scene = sceneDepth.Load(int3(glow.position.xy, 0));
    float edge = max(glow.radius * EDGE, 0.05);
    float soft = scene > 0.0 ? smoothstep(0.0, 1.0, saturate((scene - glow.position.w) / edge)) : 1.0;
    return result * soft;
}
)";

using CreateVertexShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D10Device*, const void*, SIZE_T, ID3D10VertexShader**);
using CreatePixelShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D10Device*, const void*, SIZE_T, ID3D10PixelShader**);
using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, ID3D10PixelShader*);
using OMSetRenderTargetsFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, UINT, ID3D10RenderTargetView* const*,
                                                      ID3D10DepthStencilView*);

ShaderLog logLine{};
ComPtr<ID3DBlob> glowCode, glowVertexCode;
CreateVertexShaderFn createVertexShader{};
CreatePixelShaderFn createPixelShader{};
PSSetShaderFn psSetShader{};
OMSetRenderTargetsFn omSetRenderTargets{};
void** privateTable{};
void** baseTable{};

// Render thread state.
ID3D10PixelShader* glowPs{};
ID3D10VertexShader* glowVs{};
ID3D10PixelShader* depthPs{};
ID3D10PixelShader* currentPs{};
ID3D10Resource* depthTexture{};
ComPtr<ID3D10ShaderResourceView> depthView;
UINT depthWidth{}, depthHeight{};
unsigned glowCount{};
// True from setting the linear depth shader until its R32_FLOAT target is seen. The pass after it downsamples into a
// half size R32_FLOAT target, often bound before that pass sets its own shader.
bool awaitingDepth{};
bool loggedMismatch{};

void Write(const char* message)
{
    if (logLine)
        logLine(message);
}

bool Matches(const void* code, SIZE_T length, const Checksum& checksum)
{
    return code && length > 20 && std::memcmp(code, "DXBC", 4) == 0 &&
        std::memcmp(static_cast<const std::uint8_t*>(code) + 4, checksum.bytes, sizeof(checksum.bytes)) == 0;
}

void CaptureDepth(ID3D10Device* device, ID3D10RenderTargetView* target)
{
    if (!target)
        return;
    D3D10_RENDER_TARGET_VIEW_DESC desc{};
    target->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R32_FLOAT)
        return;
    awaitingDepth = false;
    ComPtr<ID3D10Resource> resource;
    target->GetResource(&resource);
    if (!resource || resource.Get() == depthTexture)
        return;
    depthView.Reset();
    depthTexture = nullptr;
    const auto result = device->CreateShaderResourceView(resource.Get(), nullptr, &depthView);
    ComPtr<ID3D10Texture2D> texture;
    D3D10_TEXTURE2D_DESC size{};
    if (SUCCEEDED(result) && SUCCEEDED(resource.As(&texture)))
    {
        texture->GetDesc(&size);
        depthTexture = resource.Get();
        depthWidth = size.Width;
        depthHeight = size.Height;
    }
    char line[128];
    std::snprintf(line, sizeof(line), "Soft light glow reads %ux%u scene depth from 0x%p: 0x%08lX.", size.Width,
        size.Height, static_cast<void*>(resource.Get()), static_cast<unsigned long>(result));
    Write(line);
}

bool SameSize(ID3D10RenderTargetView* target)
{
    ComPtr<ID3D10Resource> resource;
    ComPtr<ID3D10Texture2D> texture;
    target->GetResource(&resource);
    if (!resource || FAILED(resource.As(&texture)))
        return false;
    D3D10_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc.Width == depthWidth && desc.Height == depthHeight;
}

void STDMETHODCALLTYPE PSSetShader(ID3D10Device* device, ID3D10PixelShader* shader)
{
    psSetShader(device, shader);
    currentPs = shader;
    awaitingDepth = false;
    if (!shader)
        return;
    if (shader == depthPs)
    {
        awaitingDepth = true;
        ComPtr<ID3D10RenderTargetView> target;
        device->OMGetRenderTargets(1, &target, nullptr);
        CaptureDepth(device, target.Get());
    }
    else if (shader == glowPs && depthView)
    {
        // Reflection passes draw glows at another size and camera. They stay stock with no depth bound.
        ComPtr<ID3D10RenderTargetView> target;
        device->OMGetRenderTargets(1, &target, nullptr);
        ID3D10ShaderResourceView* view{};
        if (target && SameSize(target.Get()))
            view = depthView.Get();
        else if (!loggedMismatch)
        {
            loggedMismatch = true;
            Write("A light glow pass draws at another size than the scene depth and stays stock.");
        }
        device->PSSetShaderResources(kDepthSlot, 1, &view);
    }
}

void STDMETHODCALLTYPE OMSetRenderTargets(ID3D10Device* device, UINT count, ID3D10RenderTargetView* const* targets,
                                          ID3D10DepthStencilView* depth)
{
    omSetRenderTargets(device, count, targets, depth);
    if (awaitingDepth && count && targets)
        CaptureDepth(device, targets[0]);
}

HRESULT STDMETHODCALLTYPE CreatePixelShader(ID3D10Device* device, const void* code, SIZE_T length,
                                            ID3D10PixelShader** shader)
{
    if (glowCode && shader && Matches(code, length, glowShader))
    {
        const auto result = createPixelShader(device, glowCode->GetBufferPointer(), glowCode->GetBufferSize(), shader);
        if (SUCCEEDED(result))
        {
            glowPs = *shader;
            char line[96];
            std::snprintf(line, sizeof(line), "Replaced light glow shader %u with the soft version.", ++glowCount);
            Write(line);
            return result;
        }
        Write("Could not create the soft light glow shader. The stock one stays.");
    }
    const auto result = createPixelShader(device, code, length, shader);
    if (SUCCEEDED(result) && shader && Matches(code, length, linearDepthShader))
    {
        depthPs = *shader;
        Write("Found the linear depth shader.");
    }
    return result;
}

bool WriteSlot(void** slot, void* value);

HRESULT STDMETHODCALLTYPE CreateVertexShader(ID3D10Device* device, const void* code, SIZE_T length,
                                             ID3D10VertexShader** shader)
{
    if (glowVertexCode && shader && Matches(code, length, glowVertexShader))
    {
        const auto result = createVertexShader(device, glowVertexCode->GetBufferPointer(),
            glowVertexCode->GetBufferSize(), shader);
        if (SUCCEEDED(result))
        {
            glowVs = *shader;
            Write("Replaced the light glow vertex shader with the soft version.");
            return result;
        }
        Write("Could not create the soft light glow vertex shader. The stock one stays.");
    }
    return createVertexShader(device, code, length, shader);
}

bool HookSlot(void** base, unsigned index, void* hook, void** original, const char* name)
{
    auto* const current = base[index];
    if (current == hook)
        return true;
    *original = current;
    if (WriteSlot(base + index, hook))
        return true;
    char line[96];
    std::snprintf(line, sizeof(line), "Could not hook %s creation.", name);
    Write(line);
    return false;
}

bool WriteSlot(void** slot, void* value)
{
    DWORD previous{};
    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &previous))
        return false;
    *slot = value;
    DWORD unused{};
    VirtualProtect(slot, sizeof(void*), previous, &unused);
    return true;
}

// Every slot jumps through the device's own table, which the runtime rewrites as state changes.
void** BuildTable(void** base)
{
    constexpr auto bytes = kTableSlots * (sizeof(void*) + kThunkBytes);
    auto* memory = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!memory)
        return nullptr;
    auto** table = reinterpret_cast<void**>(memory);
    auto* thunks = memory + kTableSlots * sizeof(void*);
    for (unsigned i = 0; i < kTableSlots; ++i)
    {
        auto* thunk = thunks + i * kThunkBytes;
        thunk[0] = 0xFF, thunk[1] = 0x25; // jmp dword ptr [base + i]
        const auto target = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base + i));
        std::memcpy(thunk + 2, &target, sizeof(target));
        thunk[6] = thunk[7] = 0xCC;
        table[i] = thunk;
    }
    psSetShader = reinterpret_cast<PSSetShaderFn>(table[kPSSetShader]);
    omSetRenderTargets = reinterpret_cast<OMSetRenderTargetsFn>(table[kOMSetRenderTargets]);
    table[kPSSetShader] = reinterpret_cast<void*>(&PSSetShader);
    table[kOMSetRenderTargets] = reinterpret_cast<void*>(&OMSetRenderTargets);
    DWORD previous{};
    if (!VirtualProtect(memory, bytes, PAGE_EXECUTE_READ, &previous))
    {
        VirtualFree(memory, 0, MEM_RELEASE);
        return nullptr;
    }
    FlushInstructionCache(GetCurrentProcess(), memory, bytes);
    return table;
}

bool Compile(const char* entry, const char* profile, float edge, ComPtr<ID3DBlob>& code)
{
    char value[32];
    std::snprintf(value, sizeof(value), "%.3f", edge);
    const D3D_SHADER_MACRO macros[]{{"EDGE", value}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> errors;
    const auto result = D3DCompile(kGlowSource, sizeof(kGlowSource) - 1, "SoftGlow", macros, nullptr, entry, profile,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(result) && errors)
        Write(static_cast<const char*>(errors->GetBufferPointer()));
    return SUCCEEDED(result);
}

bool Install(ID3D10Device* device, float edge, ShaderLog logger)
{
    logLine = logger;
    if (!device || edge <= 0.0f)
        return false;
    if ((!glowCode && !Compile("PixelMain", "ps_4_0", edge, glowCode)) ||
        (!glowVertexCode && !Compile("VertexMain", "vs_4_0", edge, glowVertexCode)))
    {
        Write("Could not compile the soft light glow shaders.");
        return false;
    }
    auto** base = *reinterpret_cast<void***>(device);
    if (base == privateTable)
        return true;
    if (!HookSlot(base, kCreatePixelShader, reinterpret_cast<void*>(&CreatePixelShader),
            reinterpret_cast<void**>(&createPixelShader), "pixel shader") ||
        !HookSlot(base, kCreateVertexShader, reinterpret_cast<void*>(&CreateVertexShader),
            reinterpret_cast<void**>(&createVertexShader), "vertex shader"))
        return false;
    if (base != baseTable)
    {
        auto** table = BuildTable(base);
        if (!table)
        {
            Write("Could not build the device table for shader swaps.");
            return false;
        }
        privateTable = table;
        baseTable = base;
    }
    if (InterlockedCompareExchangePointer(reinterpret_cast<void**>(device), privateTable, base) != base)
    {
        Write("The device table changed while shader swaps were installed.");
        return false;
    }
    char line[128];
    std::snprintf(line, sizeof(line), "Shader swaps installed: soft light glow fades over %.0f%% of each glow's radius.", edge * 100.0f);
    Write(line);
    return true;
}
}

bool InstallShaderSwaps(ID3D10Device* device, float edge, ShaderLog logger)
{
    return shaders::Install(device, edge, logger);
}
}
