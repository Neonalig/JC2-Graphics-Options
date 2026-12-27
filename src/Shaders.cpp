#include "Shaders.h"
#include "ShaderCache.h"
#include "JC2Loading.h"
#include "GpuTimer.h"
#include "Ocean.h"
#include "Scene.h"
#include "ShaderSources.h"
#include "Wake.h"
#include "WaterMap.h"
#include "WaterTextures.h"
#include "World.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <utility>
#include <vector>

namespace graphics
{
namespace shaders
{
using Microsoft::WRL::ComPtr;

// ID3D10Device1 vtable indices.
constexpr unsigned kTableSlots = 101;
constexpr unsigned kPSSetShader = 5, kVSSetShader = 7, kDrawIndexed = 8, kDraw = 9, kOMSetRenderTargets = 24,
                   kCreateVertexShader = 79, kCreatePixelShader = 82;
constexpr unsigned kThunkBytes = 8;
constexpr UINT kDepthSlot = 15, kSkySlot = 5;
// Enhanced water slots: the hardware depth copy and the pixel shader's material for the vertex shader, and the sea.
constexpr UINT kOceanSlot = 6;
// The full-size linear scene depth the water's reflections march through.
constexpr UINT kWaterDistanceSlot = 23;

/// <summary>DXBC checksum, bytes 4 to 19 of a shader blob.</summary>
struct Checksum
{
    std::uint8_t bytes[16];
};

// Stock shaders, named by the DXBC checksum a frame capture files them under. Tests point them at their own shaders.
// Light glow sprites ("halo"): texture times colour, fogged, additive.
Checksum glowShader{{0x75, 0xa9, 0x10, 0x34, 0x12, 0x77, 0x00, 0x84, 0xe6, 0x39, 0x89, 0xbf, 0xdd, 0x84, 0xe9, 0xd8}};
Checksum glowVertexShader{
    {0x31, 0x9c, 0x90, 0x73, 0x18, 0x83, 0x59, 0xa0, 0x58, 0xb1, 0xa6, 0x02, 0xb9, 0x0a, 0x23, 0x28}};
// The full-screen motion blur pass reads resolved object velocity at t2.
Checksum motionBlurShader{
    {0x3c, 0x31, 0x1f, 0xa6, 0x9d, 0xc2, 0x59, 0xe2, 0x0a, 0xeb, 0xa6, 0x86, 0xfb, 0xf8, 0x83, 0x71}};
// The game compiles one depth resolve per MSAA sample count and can create all of them together.
Checksum linearDepth2Shader{
    {0x01, 0xc7, 0x6d, 0x82, 0x6e, 0xc1, 0xac, 0xe1, 0x07, 0x23, 0x48, 0xef, 0x51, 0xfe, 0xc8, 0xb7}};
Checksum linearDepth4Shader{
    {0xc2, 0x3b, 0x25, 0xb1, 0x67, 0xce, 0xc8, 0x56, 0xc9, 0x81, 0xc2, 0x24, 0x98, 0x56, 0x8c, 0xdc}};
Checksum linearDepthShader{
    {0x90, 0x8b, 0x5a, 0xbc, 0x99, 0xc4, 0x82, 0x28, 0xd3, 0x12, 0x8c, 0x37, 0xcd, 0xd7, 0xb4, 0x90}};
// The same linear view depth from the single-sample depth buffer, drawn when MSAA is off.
Checksum linearDepthSingleShader{
    {0x4e, 0x31, 0x01, 0x24, 0xa9, 0x69, 0xe0, 0x20, 0xae, 0xbd, 0xb7, 0x1e, 0xae, 0x62, 0x4a, 0xa3}};
// Paved roads, splineroad, and dirt roads, dirtroad.
Checksum roadShader{{0xb9, 0x9e, 0x49, 0x18, 0x74, 0x46, 0xce, 0x5d, 0x3a, 0x12, 0xbd, 0x9c, 0x26, 0x34, 0x28, 0xee}};
Checksum dirtRoadShader{{0xd7, 0x2d, 0x14, 0x48, 0x6c, 0xbf, 0xcd, 0xe6, 0x0e, 0xe8, 0xa9, 0xca, 0x51, 0x3e, 0x55, 0xc6}};
// NVIDIA water surface, nvwatershader_lod0.
Checksum waterShader{{0xd0, 0xd4, 0xa9, 0x89, 0x12, 0x22, 0x69, 0xd0, 0xfa, 0xc1, 0x1f, 0x5c, 0xf8, 0x03, 0xd3, 0xc6}};
// nvwatershader_lod1 and lod2 share a pixel shader. Both grids use the same NVIDIA vertex shader.
Checksum distantWaterShader{
    {0x0e, 0x7d, 0x1f, 0x53, 0xcb, 0x07, 0xdb, 0xaa, 0x7e, 0x98, 0xdf, 0xa2, 0x32, 0x43, 0xb5, 0xa0}};
// watershader_lod0, lod1 and lod2. The standard grid has two vertex shaders and three pixel shaders.
Checksum tileWaterShader{
    {0xe3, 0x0c, 0x8b, 0x87, 0xdc, 0x7f, 0x47, 0xa8, 0x0b, 0xf1, 0x63, 0xd5, 0xda, 0xff, 0xfb, 0x74}};
Checksum tileWaterLod1{
    {0x37, 0xa5, 0xfa, 0xc2, 0xfe, 0x78, 0xfa, 0xb4, 0x1a, 0xce, 0x53, 0x51, 0xd8, 0xca, 0x92, 0xb6}};
Checksum tileWaterLod2{
    {0xe9, 0x82, 0x1c, 0x5f, 0x61, 0x58, 0xef, 0x42, 0x72, 0xce, 0xd2, 0xcd, 0xca, 0x5e, 0x16, 0x4a}};
Checksum tileWaterVertexShader{
    {0x9e, 0xeb, 0xf0, 0x83, 0xa4, 0x83, 0xdd, 0x5b, 0x97, 0x3d, 0x1a, 0x84, 0x28, 0x1d, 0xb1, 0x65}};
Checksum tileWaterVertexLod1{
    {0x3c, 0xc8, 0xec, 0xc3, 0x41, 0xc0, 0x74, 0x3a, 0x53, 0x83, 0x1d, 0xb4, 0xfc, 0x6c, 0xaa, 0x49}};
// Night stars, starsshader.
Checksum starShader{{0x5d, 0x0c, 0x83, 0xeb, 0xc6, 0xc6, 0xe1, 0x9a, 0x64, 0xaf, 0xb2, 0x0c, 0xa3, 0xe4, 0xb4, 0x9b}};
Checksum starVertexShader{{0x7d, 0xb0, 0xcb, 0xfa, 0x57, 0x67, 0x04, 0xee, 0xab, 0x7f, 0x91, 0x88, 0xc7, 0x8a, 0xa7, 0x5f}};
// Sky dome gradient, skygradientshader.
Checksum skyShader{{0x06, 0x10, 0xee, 0x5b, 0xd8, 0xc0, 0xe3, 0xe2, 0xad, 0xc2, 0x7a, 0xdc, 0x02, 0xa2, 0xdc, 0x20}};
Checksum waterVertexShader{
    {0x3c, 0xa0, 0x5b, 0x32, 0xb9, 0x8a, 0x8d, 0x7b, 0xe6, 0x77, 0x9f, 0xb4, 0x4f, 0x37, 0xf5, 0x77}};
// Rain and snow particles, the "weather" vertex shader.
Checksum precipitationShader{
    {0x88, 0x76, 0x37, 0x4a, 0xa8, 0xd3, 0x08, 0x6e, 0xba, 0x6f, 0x29, 0x81, 0x28, 0x68, 0xd3, 0x87}};
// NVIDIA HBAO vertical blur and composite, embedded in the executable.
Checksum occlusionShader{
    {0x26, 0x02, 0xbd, 0x1c, 0xd5, 0xcf, 0x5b, 0xb5, 0x63, 0xd9, 0x5e, 0x8e, 0xd8, 0xae, 0x41, 0xcf}};
Checksum skyVertexShader{
    {0xcc, 0x72, 0xc3, 0x20, 0xa5, 0xb3, 0x33, 0x12, 0x16, 0x8b, 0x4f, 0xac, 0xcd, 0x1c, 0x44, 0xc8}};
// Flat cloud layers: cloudssoft on the main view and cirrusclouds.
Checksum softCloudShader{
    {0x2b, 0x93, 0xab, 0x5e, 0x6d, 0xbe, 0xda, 0x25, 0xaa, 0x60, 0x1e, 0x81, 0x35, 0x49, 0x5b, 0x52}};
Checksum cirrusShader{{0x42, 0x64, 0x15, 0x7c, 0x5e, 0x22, 0x85, 0x03, 0x14, 0xe5, 0xfc, 0x96, 0xce, 0xfb, 0x7d, 0xcb}};

/// <summary>A stock shader and the compiled code that replaces it.</summary>
struct Swap
{
    const char* name;
    const Checksum* stock;
    bool vertex;
    ComPtr<ID3DBlob> code;
    const Checksum* alternate{};
};

using CreateVertexShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D10Device*, const void*, SIZE_T, ID3D10VertexShader**);
using CreatePixelShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D10Device*, const void*, SIZE_T, ID3D10PixelShader**);
using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, ID3D10PixelShader*);
using VSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, ID3D10VertexShader*);
using OMSetRenderTargetsFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, UINT, ID3D10RenderTargetView* const*,
                                                      ID3D10DepthStencilView*);
using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, UINT, UINT, INT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D10Device*, UINT, UINT);

ShaderLog logLine{};
const BYTE* gameImage{};
std::vector<Swap> swaps;
ComPtr<ID3DBlob> softerGlowCode;
ShaderOptions liveOptions;

// Keep both objects alive so a recycled driver address cannot select an unrelated pass.
template<class Shader>
struct LiveShader
{
    const Checksum* key;
    ComPtr<Shader> stock;
    ComPtr<Shader> enhanced;
    ComPtr<Shader> softer;
};

std::vector<LiveShader<ID3D10PixelShader>> livePixels;
std::vector<LiveShader<ID3D10VertexShader>> liveVertices;
CreateVertexShaderFn createVertexShader{};
CreatePixelShaderFn createPixelShader{};
PSSetShaderFn psSetShader{};
VSSetShaderFn vsSetShader{};
OMSetRenderTargetsFn omSetRenderTargets{};
DrawIndexedFn drawIndexed{};
DrawFn draw{};
void** privateTable{};
void** baseTable{};

// Render thread state.
ID3D10PixelShader* glowPs{};
ID3D10VertexShader* glowVs{};
ID3D10PixelShader* skyPs{};
ID3D10VertexShader* skyVs{};
// Every enhanced water shader the game created. The game creates the water vertex shader more than once and draws with
// any of them.
std::vector<ID3D10PixelShader*> waterPs;
std::vector<ID3D10VertexShader*> waterVs;
std::vector<ID3D10VertexShader*> tileVs;
std::vector<ID3D10PixelShader*> roadPs;
bool loggedWaterDraw{};
ComPtr<ID3D10Buffer> oceanConstants;
ocean::Sea sea;
ULONGLONG seaTick{};
// The sea is logged on its first draw, then every kSeaLogGap.
constexpr ULONGLONG kSeaLogGap = 30000;
ULONGLONG seaLogTime{};
bool loggedSea{};
// Enhanced water binds counted over the first kWaterCountTime after the first one, then logged once.
constexpr ULONGLONG kWaterCountTime = 10000;
ULONGLONG waterCountStart{};
unsigned waterBinds{};
bool loggedWater{};
// The enhanced sky pixel shader, created with the sky vertex shader. The game's sky pixel shader can be created before
// the swaps are installed, so the sky pass gets this one whenever the enhanced sky vertex shader is bound.
ComPtr<ID3D10PixelShader> skyPixel;
ID3D10VertexShader* currentVs{};
ID3D10PixelShader* currentPs{};
bool loggedSkyBind{};
std::vector<ID3D10PixelShader*> depthShaders;
std::vector<ID3D10PixelShader*> motionShaders;
ComPtr<ID3D10Texture2D> motionCopy;
ComPtr<ID3D10ShaderResourceView> motionView;
UINT motionWidth{}, motionHeight{};
bool captureMotion{}, motionReady{};
ID3D10Resource* depthTexture{};
ComPtr<ID3D10ShaderResourceView> depthView;
unsigned depthDraws{};
ComPtr<ID3D10Buffer> skyConstants;
ID3D10VertexShader* starVs{};
ComPtr<ID3D10Buffer> starConstants, savedStarSlot;
bool starBound{}, loggedStars{};
ComPtr<ID3D10Buffer> occlusionConstants;
ID3D10PixelShader* occlusionPs{};
bool loggedOcclusion{};
// The game's own buffer in the sky slot, put back when the next pixel shader is set.
ComPtr<ID3D10Buffer> savedSkySlot;
bool skyBound{};
ComPtr<ID3D10Buffer> wakeConstants;
wake::Trail wakeTrail;
/// <summary>A boat other than Rico's that leaves a wake, and its trail.</summary>
struct BoatTrail
{
    const void* id{};
    wake::Trail trail;
    double seen{};
};
// Twice the boats drawn, so a boat that drops out of the nearest few keeps its trail ageing out.
BoatTrail boatTrails[(wake::kSources - 1) * 2];
int loggedBoats{-1};
// The wake source last logged, and when. Changes are logged at most once per kWakeLogGap.
constexpr ULONGLONG kWakeLogGap = 2000;
wake::Source loggedWakeSource{};
const void* loggedWakeId{};
ULONGLONG wakeLogTime{};
bool loggedWakeStart{};
UINT depthWidth{}, depthHeight{};
bool loggedMismatch{}, loggedSky{};

// The HUD reuses full-size depth. Snapshot the busiest geometry pass when its depth target is unbound.
struct SubmergedCapture
{
    bool active{};
    UINT draws{}, best{};
    ComPtr<ID3D10DepthStencilView> bound;
    ComPtr<ID3D10Texture2D> copy;
    ComPtr<ID3D10ShaderResourceView> view;

    void Bind(ID3D10Device* device, ID3D10DepthStencilView* next)
    {
        if (bound.Get() == next)
            return;
        if (bound && draws > best && draws >= 32)
            Save(device);
        bound = next;
        draws = 0;
    }

    void Save(ID3D10Device* device)
    {
        ComPtr<ID3D10Resource> resource;
        ComPtr<ID3D10Texture2D> texture;
        bound->GetResource(&resource);
        if (FAILED(resource.As(&texture)))
            return;
        D3D10_TEXTURE2D_DESC d{};
        texture->GetDesc(&d);
        if (d.Width != depthWidth || d.Height != depthHeight || d.SampleDesc.Count != 1 ||
            d.ArraySize != 1 || d.MipLevels != 1)
            return;
        D3D10_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = 1;
        switch (d.Format)
        {
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
            d.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.Format = DXGI_FORMAT_R32_FLOAT;
            break;
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
            d.Format = DXGI_FORMAT_R24G8_TYPELESS;
            srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            break;
        default: return;
        }
        D3D10_TEXTURE2D_DESC previous{};
        if (copy)
            copy->GetDesc(&previous);
        if (!view || previous.Width != d.Width || previous.Height != d.Height || previous.Format != d.Format)
        {
            d.BindFlags = D3D10_BIND_SHADER_RESOURCE;
            d.MiscFlags = 0;
            view.Reset();
            copy.Reset();
            best = 0;
            if (FAILED(device->CreateTexture2D(&d, nullptr, &copy)) ||
                FAILED(device->CreateShaderResourceView(copy.Get(), &srv, &view)))
                return;
        }
        device->CopyResource(copy.Get(), texture.Get());
        best = draws;
    }
};
SubmergedCapture submerged;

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

void CaptureMotion(ID3D10Device* device)
{
    ComPtr<ID3D10ShaderResourceView> source;
    device->PSGetShaderResources(2, 1, &source);
    if (!source)
        return;
    D3D10_SHADER_RESOURCE_VIEW_DESC view{};
    source->GetDesc(&view);
    if (view.Format != DXGI_FORMAT_R8G8B8A8_UNORM || view.ViewDimension != D3D10_SRV_DIMENSION_TEXTURE2D ||
        view.Texture2D.MostDetailedMip)
        return;
    ComPtr<ID3D10Resource> resource;
    source->GetResource(&resource);
    ComPtr<ID3D10Texture2D> texture;
    if (FAILED(resource.As(&texture)))
        return;
    D3D10_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (!motionView || motionWidth != desc.Width || motionHeight != desc.Height)
    {
        const D3D10_TEXTURE2D_DESC copy{desc.Width, desc.Height, 1, 1, view.Format, {1, 0}, D3D10_USAGE_DEFAULT,
            D3D10_BIND_SHADER_RESOURCE, 0, 0};
        motionView.Reset();
        motionCopy.Reset();
        if (FAILED(device->CreateTexture2D(&copy, nullptr, &motionCopy)) ||
            FAILED(device->CreateShaderResourceView(motionCopy.Get(), nullptr, &motionView)))
        {
            captureMotion = false;
            return;
        }
        motionWidth = desc.Width;
        motionHeight = desc.Height;
    }
    // JC2 reuses render targets after post-processing. Keep this draw's data until the pre-HUD resolve.
    device->CopySubresourceRegion(motionCopy.Get(), 0, 0, 0, 0, texture.Get(), 0, nullptr);
    motionReady = true;
}

void CaptureDepth(ID3D10Device* device, ID3D10RenderTargetView* target)
{
    if (!target)
        return;
    D3D10_RENDER_TARGET_VIEW_DESC desc{};
    target->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R32_FLOAT)
        return;
    ComPtr<ID3D10Resource> resource;
    target->GetResource(&resource);
    if (!resource)
        return;
    if (resource.Get() == depthTexture)
    {
        ++depthDraws;
        return;
    }
    depthView.Reset();
    depthTexture = nullptr;
    const auto result = device->CreateShaderResourceView(resource.Get(), nullptr, &depthView);
    ComPtr<ID3D10Texture2D> texture;
    D3D10_TEXTURE2D_DESC size{};
    if (SUCCEEDED(result) && SUCCEEDED(resource.As(&texture)))
    {
        texture->GetDesc(&size);
        depthTexture = resource.Get();
        ++depthDraws;
        depthWidth = size.Width;
        depthHeight = size.Height;
    }
    char line[128];
    std::snprintf(line, sizeof(line), "Captured %ux%u scene depth from 0x%p: 0x%08lX.", size.Width,
        size.Height, static_cast<void*>(resource.Get()), static_cast<unsigned long>(result));
    Write(line);
}

// Sun shadow caster draws per cascade of the shadow atlas, one key per draw, for this frame and for the cascade's last
// drawn frame.
struct ShadowCasters
{
    bool recording{};
    UINT atlasHeight{}; // Height of the bound shadow atlas, 0 while any other target is bound.
    ID3D10DepthStencilView* lastDepth{};
    UINT lastHeight{};
    std::vector<std::uint64_t> current[3], previous[3];
    unsigned frames{}, stillFrames{};
    unsigned drawn[3]{}, stillChangedFrames[3]{};
    unsigned long long draws[3]{}, changes[3]{}, stillChanges[3]{};
    // Indexed draws outside the shadow atlas: with a pixel shader, and depth only (the depth prepass and the like).
    unsigned long long colourDraws{}, depthOnlyDraws{};
    ULONGLONG nextLog{};
} shadowCasters;
std::atomic<UINT> shadowResolution{};
bool diagnosticLogging{};
LARGE_INTEGER drawHookFrequency{};

struct DrawHookStats
{
    unsigned long long calls{};
    LONGLONG ticks{};
};
DrawHookStats indexedCpu, drawCpu, casterRecordCpu, casterCompareCpu;

// Times work owned by the hook, stopping the counter while the forwarded draw runs.
class DrawHookTimer
{
    DrawHookStats& stats;
    LARGE_INTEGER started{};

public:
    explicit DrawHookTimer(DrawHookStats& counter) : stats(counter)
    {
        if (diagnosticLogging && drawHookFrequency.QuadPart)
        {
            ++stats.calls;
            Resume();
        }
    }

    ~DrawHookTimer() { Stop(); }

    void Resume()
    {
        if (diagnosticLogging && drawHookFrequency.QuadPart)
            QueryPerformanceCounter(&started);
    }

    void Stop()
    {
        if (started.QuadPart)
        {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            stats.ticks += now.QuadPart - started.QuadPart;
            started.QuadPart = 0;
        }
    }
};

// The sun shadow atlas is a depth-only target three cascades tall.
void WatchShadowAtlas(UINT count, ID3D10RenderTargetView* const* targets, ID3D10DepthStencilView* depth)
{
    auto& casters = shadowCasters;
    casters.atlasHeight = 0;
    if (!depth || (count && targets && targets[0]))
        return;
    if (depth != casters.lastDepth)
    {
        casters.lastDepth = depth;
        casters.lastHeight = 0;
        ComPtr<ID3D10Resource> resource;
        ComPtr<ID3D10Texture2D> texture;
        depth->GetResource(&resource);
        D3D10_TEXTURE2D_DESC desc{};
        if (resource && SUCCEEDED(resource.As(&texture)))
        {
            texture->GetDesc(&desc);
            if (desc.Width && desc.Height == desc.Width * 3)
                casters.lastHeight = desc.Height;
        }
    }
    casters.atlasHeight = casters.lastHeight;
    if (casters.atlasHeight)
        shadowResolution.store(casters.atlasHeight / 3, std::memory_order_relaxed);
}

// Keys a shadow draw by its mesh range. Copies of one mesh share a key, so the count is of net changes per mesh.
void CountShadowCaster(ID3D10Device* device, UINT count, UINT start, INT base)
{
    UINT viewports = 1;
    D3D10_VIEWPORT viewport{};
    device->RSGetViewports(&viewports, &viewport);
    const UINT cascade = std::min<UINT>(viewport.TopLeftY * 3 / shadowCasters.atlasHeight, 2);
    ID3D10Buffer* indices{};
    DXGI_FORMAT format{};
    UINT offset{};
    device->IAGetIndexBuffer(&indices, &format, &offset);
    if (indices)
        indices->Release();
    constexpr std::uint64_t kMix = 0x9E3779B97F4A7C15ull;
    std::uint64_t key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(indices)) * kMix;
    key = (key ^ (static_cast<std::uint64_t>(start) << 32 | count)) * kMix;
    key = (key ^ (static_cast<std::uint64_t>(offset) << 32 | static_cast<std::uint32_t>(base))) * kMix;
    shadowCasters.current[cascade].push_back(key);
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

/// <summary>Fills and binds the star constants at VS b5: the size of a pixel in NDC, the clock and the image height
/// over 1080.</summary>
void BindStars(ID3D10Device* device)
{
    if (!starConstants)
    {
        const D3D10_BUFFER_DESC desc{16, D3D10_USAGE_DYNAMIC, D3D10_BIND_CONSTANT_BUFFER, D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &starConstants)))
        {
            Write("Could not create the star constants. The stars stay stock.");
            return;
        }
    }
    UINT count = 1;
    D3D10_VIEWPORT viewport{};
    device->RSGetViewports(&count, &viewport);
    if (!viewport.Width || !viewport.Height)
        return;
    const float values[4]{2.0f / viewport.Width, 2.0f / viewport.Height,
        static_cast<float>(GetTickCount64() % 3600000ull) / 1000.0f, viewport.Height / 1080.0f};
    void* data{};
    if (SUCCEEDED(starConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, values, sizeof(values));
        starConstants->Unmap();
    }
    if (!starBound)
        device->VSGetConstantBuffers(kSkySlot, 1, &savedStarSlot);
    ID3D10Buffer* buffer = starConstants.Get();
    device->VSSetConstantBuffers(kSkySlot, 1, &buffer);
    starBound = true;
    if (!loggedStars)
    {
        loggedStars = true;
        char line[96];
        std::snprintf(line, sizeof(line), "Drawing the stars as points at %ux%u.", viewport.Width, viewport.Height);
        Write(line);
    }
}

/// <summary>Fills and binds the sky constants: the sun direction, and the haze and fog colour another mod set.</summary>
void BindSky(ID3D10Device* device)
{
    if (!skyConstants)
    {
        const D3D10_BUFFER_DESC desc{48, D3D10_USAGE_DYNAMIC, D3D10_BIND_CONSTANT_BUFFER, D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &skyConstants)))
        {
            Write("Could not create the sky constants. The sky keeps its stock colours.");
            return;
        }
    }
    float values[12]{};
    float sun[3]{};
    if (ReadSun(gameImage, sun))
    {
        std::memcpy(values, sun, sizeof(sun));
        values[3] = 1.0f;
    }
    const auto weather = BlendedAtmosphere(gameImage);
    values[4] = weather.haze;
    std::memcpy(values + 8, weather.fogColor, sizeof(weather.fogColor));
    values[11] = weather.fogColorWeight;
    void* data{};
    if (SUCCEEDED(skyConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, values, sizeof(values));
        skyConstants->Unmap();
    }
    savedSkySlot.Reset();
    device->PSGetConstantBuffers(kSkySlot, 1, &savedSkySlot);
    ID3D10Buffer* buffer = skyConstants.Get();
    device->PSSetConstantBuffers(kSkySlot, 1, &buffer);
    skyBound = true;
    if (!loggedSky)
    {
        loggedSky = true;
        char line[128];
        std::snprintf(line, sizeof(line), "The sky reads the sun at %.3f, %.3f, %.3f%s.", values[0], values[1], values[2],
            values[3] > 0.0f ? "" : ", not loaded yet");
        Write(line);
    }
}

/// <summary>Fills and binds the occlusion fade constants from the Height Fog and the fade distances.</summary>
void BindOcclusion(ID3D10Device* device)
{
    // Occlusion fades out between these distances in metres.
    constexpr float kFadeStart = 120.0f, kFadeEnd = 600.0f;
    if (!occlusionConstants)
    {
        const D3D10_BUFFER_DESC desc{16, D3D10_USAGE_DYNAMIC, D3D10_BIND_CONSTANT_BUFFER, D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &occlusionConstants)))
        {
            Write("Could not create the occlusion fade constants. Occlusion keeps its stock fade.");
            return;
        }
    }
    const float values[4]{FogAtCamera(), kFadeStart, kFadeEnd, 0.0f};
    void* data{};
    if (SUCCEEDED(occlusionConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, values, sizeof(values));
        occlusionConstants->Unmap();
    }
    savedSkySlot.Reset();
    device->PSGetConstantBuffers(kSkySlot, 1, &savedSkySlot);
    ID3D10Buffer* buffer = occlusionConstants.Get();
    device->PSSetConstantBuffers(kSkySlot, 1, &buffer);
    skyBound = true;
    if (!loggedOcclusion)
    {
        loggedOcclusion = true;
        char line[128];
        std::snprintf(line, sizeof(line), "Ambient occlusion fades from %.0f to %.0f m and with fog %.6f per metre.",
            values[1], values[2], values[0]);
        Write(line);
    }
}

const char* WakeName(wake::Source source)
{
    switch (source)
    {
    case wake::Source::Swimmer:
        return "Rico in the water";
    case wake::Source::Boat:
        return "Rico's boat";
    case wake::Source::Vehicle:
        return "Rico's vehicle in the water";
    default:
        return "nothing";
    }
}

/// <summary>Records the wake source and binds the trail for the enhanced water shader.</summary>
void BindWake(ID3D10Device* device)
{
    if (!wakeConstants)
    {
        const D3D10_BUFFER_DESC desc{sizeof(wake::Set), D3D10_USAGE_DYNAMIC, D3D10_BIND_CONSTANT_BUFFER,
            D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &wakeConstants)))
        {
            Write("Could not create the wake constants. Water draws without wakes.");
            return;
        }
    }
    const ULONGLONG now = GetTickCount64();
    const double time = static_cast<double>(now) / 1000.0;
    const auto reading = wake::ReadSource(gameImage);
    const bool active = reading.source != wake::Source::None;
    wakeTrail.Update(time, active, reading.position[0], reading.position[2], wake::HalfWidth(reading.source));
    if ((reading.source != loggedWakeSource || reading.id != loggedWakeId || !loggedWakeStart) &&
        now - wakeLogTime >= kWakeLogGap)
    {
        loggedWakeStart = true;
        loggedWakeSource = reading.source;
        loggedWakeId = reading.id;
        wakeLogTime = now;
        char line[160];
        std::snprintf(line, sizeof(line), active ? "Wake tracking %s at %.1f, %.1f, %.1f." : "Wake tracking %s.",
            WakeName(reading.source), reading.position[0], reading.position[1], reading.position[2]);
        Write(line);
    }
    // Other boats near Rico: each keeps its trail by id, a free slot taking a new boat once its old trail has aged out.
    constexpr int kTracked = static_cast<int>(std::size(boatTrails));
    wake::Reading boats[kTracked];
    const int found = wake::ReadBoats(gameImage, reading.position[0], reading.position[2], wake::kBoatRange, boats, kTracked);
    const double lifetime = wake::kSamples * wake::kInterval;
    bool seen[kTracked]{};
    for (int i = 0; i < found; ++i)
    {
        if (boats[i].id == reading.id)
            continue;
        int slot = -1, stale = -1;
        for (int j = 0; j < kTracked; ++j)
        {
            if (boatTrails[j].id == boats[i].id)
                slot = j;
            else if (!seen[j] && (stale < 0 || boatTrails[j].seen < boatTrails[stale].seen))
                stale = j;
        }
        if (slot < 0 && stale >= 0 && time - boatTrails[stale].seen > lifetime)
            boatTrails[slot = stale] = {boats[i].id, {}, time};
        if (slot < 0)
            continue;
        seen[slot] = true;
        boatTrails[slot].seen = time;
        boatTrails[slot].trail.Update(time, true, boats[i].position[0], boats[i].position[2], wake::HalfWidth(wake::Source::Boat));
    }
    for (int j = 0; j < kTracked; ++j)
        if (!seen[j])
            boatTrails[j].trail.Update(time, false, 0.0f, 0.0f, 0.0f);
    wake::Set constants;
    wakeTrail.Fill(time, constants.sources[0]);
    // The nearest live trails take the remaining sources.
    wake::Constants filled[kTracked];
    float range[kTracked];
    for (int j = 0; j < kTracked; ++j)
    {
        boatTrails[j].trail.Fill(time, filled[j]);
        range[j] = filled[j].terms[0] >= 2.0f ? std::hypot(filled[j].trail[0][0] - reading.position[0],
            filled[j].trail[0][1] - reading.position[2]) : 1e9f;
    }
    int drawn = 0;
    for (int s = 1; s < wake::kSources; ++s)
    {
        const auto nearest = std::min_element(range, range + kTracked) - range;
        if (range[nearest] >= 1e9f)
            break;
        constants.sources[s] = filled[nearest];
        range[nearest] = 1e9f;
        ++drawn;
    }
    if (drawn != loggedBoats && now - wakeLogTime >= kWakeLogGap)
    {
        loggedBoats = drawn;
        wakeLogTime = now;
        char line[128];
        std::snprintf(line, sizeof(line), "Wake tracking %d other boats within %.0f m, %d in the water nearby.", drawn,
            wake::kBoatRange, found);
        Write(line);
    }
    void* data{};
    if (SUCCEEDED(wakeConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, &constants, sizeof(constants));
        wakeConstants->Unmap();
    }
    savedSkySlot.Reset();
    device->PSGetConstantBuffers(kSkySlot, 1, &savedSkySlot);
    ID3D10Buffer* buffer = wakeConstants.Get();
    device->PSSetConstantBuffers(kSkySlot, 1, &buffer);
    skyBound = true;
}

/// <summary>Moves the sea to the current time and weather once per tick and returns its constants, or null.</summary>
ID3D10Buffer* OceanConstants(ID3D10Device* device)
{
    if (!oceanConstants)
    {
        const D3D10_BUFFER_DESC desc{sizeof(ocean::Constants), D3D10_USAGE_DYNAMIC, D3D10_BIND_CONSTANT_BUFFER,
            D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &oceanConstants)))
        {
            Write("Could not create the sea constants. Water draws without waves.");
            return nullptr;
        }
    }
    const ULONGLONG now = GetTickCount64();
    if (now == seaTick)
        return oceanConstants.Get();
    seaTick = now;
    const bool instant = ConsumeSeaReset();
    if (instant)
        sea = {};
    const auto weather = CurrentWeather(gameImage);
    const float rain = weather.precipitation * (1.0f - weather.snowShare - weather.dustShare);
    sea.Update(static_cast<double>(now) / 1000.0,
        {weather.windSpeed, {weather.windDirection[0], weather.windDirection[1]}, rain, weather.precipitation * weather.snowShare});
    ocean::Constants constants;
    sea.Fill(constants);
    void* data{};
    if (SUCCEEDED(oceanConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, &constants, sizeof(constants));
        oceanConstants->Unmap();
    }
    if (instant || !loggedSea || now - seaLogTime >= kSeaLogGap)
    {
        const auto* tallest = &constants.waves[0];
        for (const auto& wave : constants.waves)
            tallest = wave[3] > (*tallest)[3] ? &wave : tallest;
        const float k = std::max((*tallest)[2], 1e-3f);
        char line[320];
        std::snprintf(line, sizeof(line), "%s the sea: wind %.1f m/s towards %.2f, %.2f, significant wave height %.2f m, "
            "storm %.2f, rain %.2f, snow %.2f; tallest waves %.1f m long at %.1f m/s, held back over water 3 to 15 m deep.",
            loggedSea ? "Drawing" : "Started drawing", constants.wind[2], constants.wind[0], constants.wind[1],
            ocean::SignificantHeight(constants.wind[2]), constants.wind[3], constants.weather[0], constants.weather[1],
            6.2831853f / k, std::sqrt(9.81f / k));
        Write(line);
        loggedSea = true;
        seaLogTime = now;
    }
    return oceanConstants.Get();
}

/// <summary>Watches the water's lighting constants for the jumps the game's lightning makes, and logs which change.</summary>
/// <remarks>Copies the pixel globals to a staging ring every 50 ms and reads the copy from three samples back, so the
/// render thread never waits. Compares the sun, ambient, fog and water colours with their averages over about 2 s.</remarks>
class FlashWatch
{
public:
    void Sample(ID3D10Device* device)
    {
        const ULONGLONG now = GetTickCount64();
        if (now - last_ < 50)
            return;
        // A gap of a second or more is a load or a pause: the averages start over.
        if (now - last_ >= 1000)
            samples_ = 0;
        last_ = now;
        ComPtr<ID3D10Buffer> globals;
        device->PSGetConstantBuffers(0, 1, &globals);
        if (!globals)
            return;
        D3D10_BUFFER_DESC desc{};
        globals->GetDesc(&desc);
        if (desc.ByteWidth < 15 * 16)
            return;
        auto& slot = ring_[next_ % kRing];
        if (!slot)
        {
            const D3D10_BUFFER_DESC staging{15 * 16, D3D10_USAGE_STAGING, 0, D3D10_CPU_ACCESS_READ, 0};
            if (FAILED(device->CreateBuffer(&staging, nullptr, &slot)))
                return;
        }
        const D3D10_BOX box{0, 0, 0, 15 * 16, 1, 1};
        device->CopySubresourceRegion(slot.Get(), 0, 0, 0, 0, globals.Get(), 0, &box);
        ++next_;
        if (next_ < kRing)
            return;
        auto& oldest = ring_[next_ % kRing];
        void* data{};
        if (FAILED(oldest->Map(D3D10_MAP_READ, D3D10_MAP_FLAG_DO_NOT_WAIT, &data)))
            return;
        float values[15][4];
        std::memcpy(values, data, sizeof(values));
        oldest->Unmap();
        Compare(values, now);
    }

private:
    static constexpr unsigned kRing = 3;
    // Samples before a jump counts, about 4 s, and the longest a flash lasts, about 1 s.
    static constexpr unsigned kSettle = 80, kFlashSamples = 20;
    static constexpr int kWatched[4] = {3, 10, 13, 14};
    static constexpr const char* kNames[4] = {"sun colour", "ambient", "fog colour", "water colour"};

    void Compare(const float (&values)[15][4], ULONGLONG now)
    {
        float luma[4];
        bool jumped = false;
        for (int i = 0; i < 4; ++i)
        {
            const auto& v = values[kWatched[i]];
            luma[i] = 0.2125f * v[0] + 0.7154f * v[1] + 0.0721f * v[2];
            if (samples_ >= kSettle && average_[i] > 1e-4f && luma[i] > average_[i] * 1.3f + 0.02f)
                jumped = true;
        }
        // A flash is brief: a rise that ends within kFlashSamples is logged when it ends, with its peak. A rise that
        // holds is the time of day or the weather changing, and the averages follow it.
        if (jumped)
        {
            for (int i = 0; i < 4; ++i)
                peak_[i] = held_ ? std::max(peak_[i], luma[i]) : luma[i];
            ++held_;
        }
        else if (held_)
        {
            if (held_ <= kFlashSamples && now - logged_ >= 2000)
            {
                logged_ = now;
                char line[256];
                std::snprintf(line, sizeof(line), "Lightning flash in the water constants: %s %.3f (average %.3f), %s "
                    "%.3f (%.3f), %s %.3f (%.3f), %s %.3f (%.3f).", kNames[0], peak_[0], average_[0], kNames[1], peak_[1],
                    average_[1], kNames[2], peak_[2], average_[2], kNames[3], peak_[3], average_[3]);
                Write(line);
            }
            held_ = 0;
        }
        if (!jumped || held_ > kFlashSamples)
            for (int i = 0; i < 4; ++i)
                average_[i] = samples_ ? average_[i] + (luma[i] - average_[i]) * (samples_ < kSettle ? 0.2f : 0.025f) : luma[i];
        ++samples_;
    }

    ComPtr<ID3D10Buffer> ring_[kRing];
    unsigned next_{};
    ULONGLONG last_{}, logged_{};
    unsigned samples_{}, held_{};
    float average_[4]{}, peak_[4]{};
};

FlashWatch flashWatch;

/// <summary>Device slots the enhanced water binds for one draw, and what they held before.</summary>
struct WaterSlots
{
    ComPtr<ID3D10Buffer> vertexOcean, pixelOcean;
    ComPtr<ID3D10ShaderResourceView> sceneDistance, vertexMap, pixelMap;
    ID3D10ShaderResourceView* packViews[water::kCount]{};
    ID3D10SamplerState* packSampler{};
};

/// <summary>Returns the width and height of a 2D texture view, or 0 by 0.</summary>
std::pair<UINT, UINT> ViewSize(ID3D10ShaderResourceView* view)
{
    if (!view)
        return {0, 0};
    ComPtr<ID3D10Resource> resource;
    ComPtr<ID3D10Texture2D> texture;
    view->GetResource(&resource);
    D3D10_TEXTURE2D_DESC desc{};
    if (resource && SUCCEEDED(resource.As(&texture)))
        texture->GetDesc(&desc);
    return {desc.Width, desc.Height};
}

/// <summary>Logs the size of each screen texture the water reads, once.</summary>
void LogWaterInputs(ID3D10Device* device)
{
    static bool logged{};
    if (logged)
        return;
    logged = true;
    ComPtr<ID3D10ShaderResourceView> views[24];
    ID3D10ShaderResourceView* raw[24]{};
    device->PSGetShaderResources(0, 24, raw);
    for (int i = 0; i < 24; ++i)
        views[i].Attach(raw[i]);
    ComPtr<ID3D10RenderTargetView> target;
    device->OMGetRenderTargets(1, &target, nullptr);
    D3D10_TEXTURE2D_DESC desc{};
    if (target)
    {
        ComPtr<ID3D10Resource> resource;
        ComPtr<ID3D10Texture2D> texture;
        target->GetResource(&resource);
        if (resource && SUCCEEDED(resource.As(&texture)))
            texture->GetDesc(&desc);
    }
    const auto reflection = ViewSize(views[1].Get()), scene = ViewSize(views[5].Get()), depth = ViewSize(views[7].Get()),
               distance = ViewSize(views[kWaterDistanceSlot].Get());
    char line[256];
    std::snprintf(line, sizeof(line), "The water draws into %ux%u at %u samples, quality %u, and reads the reflection at "
        "%ux%u, the scene copy at %ux%u, the depth copy at %ux%u and the linear depth at %ux%u.", desc.Width, desc.Height,
        desc.SampleDesc.Count, desc.SampleDesc.Quality, reflection.first,
        reflection.second, scene.first, scene.second, depth.first, depth.second, distance.first, distance.second);
    Write(line);
}

/// <summary>Gives the enhanced water shaders the sea, the scene's linear depth, the texture pack and the world water map.</summary>
void BindWater(ID3D10Device* device, WaterSlots& saved)
{
    device->VSGetConstantBuffers(kOceanSlot, 1, &saved.vertexOcean);
    device->PSGetConstantBuffers(kOceanSlot, 1, &saved.pixelOcean);
    ID3D10Buffer* constants = OceanConstants(device);
    device->VSSetConstantBuffers(kOceanSlot, 1, &constants);
    device->PSSetConstantBuffers(kOceanSlot, 1, &constants);
    flashWatch.Sample(device);
    device->PSGetShaderResources(kWaterDistanceSlot, 1, &saved.sceneDistance);
    ComPtr<ID3D10RenderTargetView> target;
    device->OMGetRenderTargets(1, &target, nullptr);
    ID3D10ShaderResourceView* distance = target && SameSize(target.Get()) ? depthView.Get() : nullptr;
    device->PSSetShaderResources(kWaterDistanceSlot, 1, &distance);
    device->PSGetShaderResources(water::kFirstSlot, water::kCount, saved.packViews);
    device->PSGetSamplers(water::kSamplerSlot, 1, &saved.packSampler);
    water::Bind(device, &Write);
    device->VSGetShaderResources(watermap::kSlot, 1, &saved.vertexMap);
    device->PSGetShaderResources(watermap::kSlot, 1, &saved.pixelMap);
    watermap::Bind(device);
    LogWaterInputs(device);
}

void RestoreWater(ID3D10Device* device, const WaterSlots& saved)
{
    ID3D10Buffer* vertexOcean = saved.vertexOcean.Get();
    ID3D10Buffer* pixelOcean = saved.pixelOcean.Get();
    device->VSSetConstantBuffers(kOceanSlot, 1, &vertexOcean);
    device->PSSetConstantBuffers(kOceanSlot, 1, &pixelOcean);
    ID3D10ShaderResourceView* distance = saved.sceneDistance.Get();
    device->PSSetShaderResources(kWaterDistanceSlot, 1, &distance);
    device->PSSetShaderResources(water::kFirstSlot, water::kCount, saved.packViews);
    device->PSSetSamplers(water::kSamplerSlot, 1, &saved.packSampler);
    ID3D10ShaderResourceView* vertexMap = saved.vertexMap.Get();
    ID3D10ShaderResourceView* pixelMap = saved.pixelMap.Get();
    device->VSSetShaderResources(watermap::kSlot, 1, &vertexMap);
    device->PSSetShaderResources(watermap::kSlot, 1, &pixelMap);
    for (auto* pack : saved.packViews)
        if (pack)
            pack->Release();
    if (saved.packSampler)
        saved.packSampler->Release();
}

/// <summary>Returns the 1-based position of shader among shaders, or 0 when absent or null.</summary>
template <typename T>
unsigned Position(const std::vector<T*>& shaders, T* shader)
{
    const auto found = std::find(shaders.begin(), shaders.end(), shader);
    return shader && found != shaders.end() ? static_cast<unsigned>(found - shaders.begin()) + 1 : 0;
}

/// <summary>Returns whether the next draw uses an enhanced water shader.</summary>
bool DrawsWater()
{
    const unsigned vertex = Position(waterVs, currentVs), pixel = Position(waterPs, currentPs);
    if (!vertex && !pixel)
        return false;
    if (!loggedWaterDraw)
    {
        loggedWaterDraw = true;
        char line[160];
        std::snprintf(line, sizeof(line), "Drawing the water with vertex shader %u of %u and pixel shader %u of %u "
            "(0 is a stock shader).", vertex, static_cast<unsigned>(waterVs.size()), pixel,
            static_cast<unsigned>(waterPs.size()));
        Write(line);
    }
    return true;
}

// Read the stock tile width only once per grid and without waiting on the render thread.
void LogWaterGrid(ID3D10Device* device, UINT count)
{
    if (!diagnosticLogging || !Position(tileVs, currentVs))
        return;
    static ComPtr<ID3D10Buffer> staged;
    static UINT pending{}, seen[8]{};
    static D3D10_PRIMITIVE_TOPOLOGY topology{};
    if (pending)
    {
        void* data{};
        const auto result = staged->Map(D3D10_MAP_READ, D3D10_MAP_FLAG_DO_NOT_WAIT, &data);
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (SUCCEEDED(result))
        {
            const float width = static_cast<const float*>(data)[3];
            staged->Unmap();
            char line[160];
            std::snprintf(line, sizeof(line), "Standard water tile: %.2f m wide, %u indices, topology %u.",
                width, pending, static_cast<unsigned>(topology));
            Write(line);
        }
        pending = 0;
    }
    if (!count || std::find(std::begin(seen), std::end(seen), count) != std::end(seen))
        return;
    const auto slot = std::find(std::begin(seen), std::end(seen), 0u);
    if (slot == std::end(seen)) return;
    *slot = count;
    ComPtr<ID3D10Buffer> tile;
    device->VSGetConstantBuffers(2, 1, &tile);
    if (!tile) return;
    D3D10_BUFFER_DESC desc{};
    tile->GetDesc(&desc);
    if (desc.ByteWidth < 16) return;
    desc = {desc.ByteWidth, D3D10_USAGE_STAGING, 0, D3D10_CPU_ACCESS_READ, 0};
    if (FAILED(device->CreateBuffer(&desc, nullptr, &staged))) return;
    device->IAGetPrimitiveTopology(&topology);
    device->CopyResource(staged.Get(), tile.Get());
    pending = count;
}

void STDMETHODCALLTYPE DrawIndexed(ID3D10Device* device, UINT count, UINT start, INT base)
{
    DrawHookTimer timing(indexedCpu);
    if (submerged.active && submerged.bound)
        ++submerged.draws;
    if (shadowCasters.recording)
    {
        if (shadowCasters.atlasHeight)
        {
            DrawHookTimer record(casterRecordCpu);
            CountShadowCaster(device, count, start, base);
        }
        else if (currentPs)
            ++shadowCasters.colourDraws;
        else
            ++shadowCasters.depthOnlyDraws;
    }
    if (starVs && currentVs == starVs)
        BindStars(device);
    if (Position(roadPs, currentPs))
    {
        gpu::Begin(device, gpu::kRoads);
        timing.Stop();
        drawIndexed(device, count, start, base);
        timing.Resume();
        return gpu::End(device, gpu::kRoads);
    }
    if (!DrawsWater())
    {
        timing.Stop();
        return drawIndexed(device, count, start, base);
    }
    LogWaterGrid(device, count);
    WaterSlots saved;
    BindWater(device, saved);
    gpu::Begin(device, gpu::kWater);
    timing.Stop();
    drawIndexed(device, count, start, base);
    timing.Resume();
    gpu::End(device, gpu::kWater);
    RestoreWater(device, saved);
}

void STDMETHODCALLTYPE Draw(ID3D10Device* device, UINT count, UINT start)
{
    DrawHookTimer timing(drawCpu);
    if (captureMotion && count == 3 && currentPs && Position(motionShaders, currentPs))
        CaptureMotion(device);
    // The star quads read the viewport, which is only certain at the draw.
    if (starVs && currentVs == starVs)
        BindStars(device);
    // The linear depth pass draws one full-screen triangle; its target is only certain at the draw.
    if (currentPs && Position(depthShaders, currentPs))
    {
        ComPtr<ID3D10RenderTargetView> target;
        device->OMGetRenderTargets(1, &target, nullptr);
        CaptureDepth(device, target.Get());
    }
    if (!DrawsWater())
    {
        timing.Stop();
        return draw(device, count, start);
    }
    WaterSlots saved;
    BindWater(device, saved);
    gpu::Begin(device, gpu::kWater);
    timing.Stop();
    draw(device, count, start);
    timing.Resume();
    gpu::End(device, gpu::kWater);
    RestoreWater(device, saved);
}

/// <summary>Returns the enhanced sky pixel shader in place of any pixel shader drawn with the enhanced sky vertex shader.</summary>
ID3D10PixelShader* SkyPixel(ID3D10PixelShader* shader)
{
    if (!shader || !skyPixel || !skyVs || currentVs != skyVs || shader == skyPixel.Get())
        return shader;
    if (!loggedSkyBind)
    {
        loggedSkyBind = true;
        Write("Drawing the sky with the enhanced sky shader.");
    }
    return skyPixel.Get();
}

template<class Shader>
Shader* SelectShader(Shader* shader, const std::vector<LiveShader<Shader>>& variants, bool* glow = nullptr)
{
    if (!shader)
        return nullptr;
    for (const auto& variant : variants)
    {
        // State restoration can pass the already substituted shader back to the device.
        if (shader != variant.stock.Get() && shader != variant.enhanced.Get() && shader != variant.softer.Get())
            continue;
        const auto* key = variant.key;
        if (key == &glowShader || key == &glowVertexShader)
        {
            // The enhanced pixel shader needs the extra radius output from the vertex shader.
            if (!glowPs || !glowVs || liveOptions.glowEdge <= 0)
                return variant.stock.Get();
            if (glow)
                *glow = true;
            if (liveOptions.glowEdge > 0.5f && variant.softer)
                return variant.softer.Get();
            return variant.enhanced.Get();
        }
        const bool enabled = key == &precipitationShader ? liveOptions.precipitation > 0 :
            key == &roadShader || key == &dirtRoadShader ? liveOptions.terrain > 0 : liveOptions.hideClouds;
        return enabled ? variant.enhanced.Get() : variant.stock.Get();
    }
    return shader;
}

void STDMETHODCALLTYPE PSSetShader(ID3D10Device* device, ID3D10PixelShader* shader)
{
    bool glow = false;
    shader = SelectShader(shader, livePixels, &glow);
    shader = SkyPixel(shader);
    currentPs = shader;
    psSetShader(device, shader);
    if (skyBound && shader != skyPs && shader != skyPixel.Get() && shader != occlusionPs)
    {
        ID3D10Buffer* saved = savedSkySlot.Get();
        device->PSSetConstantBuffers(kSkySlot, 1, &saved);
        savedSkySlot.Reset();
        skyBound = false;
    }
    if (!shader)
        return;
    if ((glow || shader == glowPs) && depthView)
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
    else if (shader == skyPs || shader == skyPixel.Get())
        BindSky(device);
    else if (shader == occlusionPs)
        BindOcclusion(device);
    else if (Position(waterPs, shader))
    {
        BindWake(device);
        if (loggedWater)
            return;
        const ULONGLONG now = GetTickCount64();
        if (!waterCountStart)
            waterCountStart = now;
        ++waterBinds;
        if (now - waterCountStart >= kWaterCountTime)
        {
            loggedWater = true;
            char line[128];
            std::snprintf(line, sizeof(line), "Bound the enhanced water shader %u times in %.0f s.", waterBinds,
                static_cast<double>(now - waterCountStart) / 1000.0);
            Write(line);
        }
    }
}

void STDMETHODCALLTYPE VSSetShader(ID3D10Device* device, ID3D10VertexShader* shader)
{
    shader = SelectShader(shader, liveVertices);
    vsSetShader(device, shader);
    currentVs = shader;
    if (starBound && shader != starVs)
    {
        ID3D10Buffer* saved = savedStarSlot.Get();
        device->VSSetConstantBuffers(kSkySlot, 1, &saved);
        savedStarSlot.Reset();
        starBound = false;
    }
    // The sky pixel shader may already be bound when the sky vertex shader follows it.
    if (currentPs && SkyPixel(currentPs) != currentPs)
        PSSetShader(device, currentPs);
}

void STDMETHODCALLTYPE OMSetRenderTargets(ID3D10Device* device, UINT count, ID3D10RenderTargetView* const* targets,
                                          ID3D10DepthStencilView* depth)
{
    omSetRenderTargets(device, count, targets, depth);
    if (submerged.active)
        submerged.Bind(device, depth);
    const bool wasAtlas = shadowCasters.atlasHeight != 0;
    WatchShadowAtlas(count, targets, depth);
    // Shadows time from the first atlas bind of a frame to the last unbind.
    if (shadowCasters.atlasHeight && !wasAtlas)
        gpu::Begin(device, gpu::kShadows);
    else if (wasAtlas && !shadowCasters.atlasHeight)
        gpu::End(device, gpu::kShadows);
}

/// <summary>Returns the swap for a stock shader blob, or null.</summary>
const Swap* Find(const void* code, SIZE_T length, bool vertex)
{
    for (const auto& swap : swaps)
        if (swap.vertex == vertex && (Matches(code, length, *swap.stock) ||
            (swap.alternate && Matches(code, length, *swap.alternate))))
            return &swap;
    return nullptr;
}

// The driver can recycle a released shader's address for an unrelated pass.
void ForgetShader(ID3D10VertexShader* shader)
{
    waterVs.erase(std::remove(waterVs.begin(), waterVs.end(), shader), waterVs.end());
    tileVs.erase(std::remove(tileVs.begin(), tileVs.end(), shader), tileVs.end());
    if (glowVs == shader) glowVs = nullptr;
    if (skyVs == shader) skyVs = nullptr;
    if (starVs == shader) starVs = nullptr;
}

void ForgetShader(ID3D10PixelShader* shader)
{
    waterPs.erase(std::remove(waterPs.begin(), waterPs.end(), shader), waterPs.end());
    roadPs.erase(std::remove(roadPs.begin(), roadPs.end(), shader), roadPs.end());
    if (glowPs == shader) glowPs = nullptr;
    if (skyPs == shader) skyPs = nullptr;
    if (occlusionPs == shader) occlusionPs = nullptr;
    depthShaders.erase(std::remove(depthShaders.begin(), depthShaders.end(), shader), depthShaders.end());
    motionShaders.erase(std::remove(motionShaders.begin(), motionShaders.end(), shader), motionShaders.end());
}

void Replaced(const Swap& swap, void* shader, bool live = false)
{
    if (swap.stock == &glowShader)
        glowPs = static_cast<ID3D10PixelShader*>(shader);
    else if (swap.stock == &glowVertexShader)
        glowVs = static_cast<ID3D10VertexShader*>(shader);
    else if (swap.stock == &skyShader)
        skyPs = static_cast<ID3D10PixelShader*>(shader);
    else if (swap.stock == &skyVertexShader)
        skyVs = static_cast<ID3D10VertexShader*>(shader);
    else if (swap.stock == &starVertexShader)
        starVs = static_cast<ID3D10VertexShader*>(shader);
    else if (swap.stock == &waterShader || swap.stock == &distantWaterShader ||
             swap.stock == &tileWaterShader || swap.stock == &tileWaterLod1)
        waterPs.push_back(static_cast<ID3D10PixelShader*>(shader));
    else if (swap.stock == &waterVertexShader || swap.stock == &tileWaterVertexShader)
    {
        waterVs.push_back(static_cast<ID3D10VertexShader*>(shader));
        if (swap.stock == &tileWaterVertexShader)
            tileVs.push_back(static_cast<ID3D10VertexShader*>(shader));
    }
    else if (swap.stock == &roadShader || swap.stock == &dirtRoadShader)
        roadPs.push_back(static_cast<ID3D10PixelShader*>(shader));
    else if (swap.stock == &occlusionShader)
        occlusionPs = static_cast<ID3D10PixelShader*>(shader);
    char line[96];
    std::snprintf(line, sizeof(line), live ? "Prepared the %s shader for live switching." : "Replaced the %s shader.",
        swap.name);
    Write(line);
}

void Failed(const Swap& swap, HRESULT result)
{
    char line[128];
    std::snprintf(line, sizeof(line), "Could not create the %s shader: 0x%08lX. The stock one stays.", swap.name,
        static_cast<unsigned long>(result));
    Write(line);
}

template<class Shader, class Create>
HRESULT CreateLiveShader(ID3D10Device* device, const void* code, SIZE_T length, Shader** shader, const Swap& swap,
                         Create create, std::vector<LiveShader<Shader>>& variants)
{
    const auto result = create(device, code, length, shader);
    if (FAILED(result) || !*shader)
        return result;
    for (const auto& variant : variants)
        if (variant.stock.Get() == *shader)
            return result;
    ForgetShader(*shader);
    LiveShader<Shader> variant{swap.stock, *shader, {}, {}};
    auto hr = create(device, swap.code->GetBufferPointer(), swap.code->GetBufferSize(), &variant.enhanced);
    if (SUCCEEDED(hr) && swap.stock == &glowShader)
        hr = create(device, softerGlowCode->GetBufferPointer(), softerGlowCode->GetBufferSize(), &variant.softer);
    if (FAILED(hr))
    {
        Failed(swap, hr);
        return result;
    }
    ForgetShader(variant.enhanced.Get());
    if (variant.softer)
        ForgetShader(variant.softer.Get());
    Replaced(swap, variant.enhanced.Get(), true);
    variants.push_back(std::move(variant));
    return result;
}

HRESULT STDMETHODCALLTYPE CreatePixelShader(ID3D10Device* device, const void* code, SIZE_T length,
                                            ID3D10PixelShader** shader)
{
    if (const auto* swap = shader ? Find(code, length, false) : nullptr)
    {
        if (liveOptions.live && (swap->stock == &glowShader || swap->stock == &roadShader ||
            swap->stock == &dirtRoadShader || swap->stock == &softCloudShader || swap->stock == &cirrusShader))
            return CreateLiveShader(device, code, length, shader, *swap, createPixelShader, livePixels);
        const auto result = createPixelShader(device, swap->code->GetBufferPointer(), swap->code->GetBufferSize(), shader);
        if (SUCCEEDED(result))
        {
            ForgetShader(*shader);
            Replaced(*swap, *shader);
            return result;
        }
        Failed(*swap, result);
    }
    const auto result = createPixelShader(device, code, length, shader);
    if (SUCCEEDED(result) && shader)
        ForgetShader(*shader);
    if (SUCCEEDED(result) && shader && *shader)
    {
        if (Matches(code, length, motionBlurShader))
            motionShaders.push_back(*shader);
        const Checksum* variants[]{&linearDepthSingleShader, &linearDepth2Shader, &linearDepth4Shader, &linearDepthShader};
        for (unsigned i = 0; i < std::size(variants); ++i)
            if (Matches(code, length, *variants[i]))
            {
                depthShaders.push_back(*shader);
                char line[80];
                std::snprintf(line, sizeof(line), "Found the %ux linear depth shader.", 1u << i);
                Write(line);
                break;
            }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreateVertexShader(ID3D10Device* device, const void* code, SIZE_T length,
                                             ID3D10VertexShader** shader)
{
    if (const auto* swap = shader ? Find(code, length, true) : nullptr)
    {
        if (liveOptions.live && (swap->stock == &glowVertexShader || swap->stock == &precipitationShader))
            return CreateLiveShader(device, code, length, shader, *swap, createVertexShader, liveVertices);
        const auto result = createVertexShader(device, swap->code->GetBufferPointer(), swap->code->GetBufferSize(), shader);
        if (SUCCEEDED(result))
        {
            ForgetShader(*shader);
            Replaced(*swap, *shader);
            if (swap->stock == &skyVertexShader && !skyPixel)
                for (std::size_t i = 0; i < swaps.size(); ++i)
                    if (swaps[i].stock == &skyShader)
                    {
                        const auto pixel = createPixelShader(device, swaps[i].code->GetBufferPointer(),
                            swaps[i].code->GetBufferSize(), &skyPixel);
                        if (FAILED(pixel))
                            Failed(swaps[i], pixel);
                        else
                            ForgetShader(skyPixel.Get());
                    }
            return result;
        }
        Failed(*swap, result);
    }
    const auto result = createVertexShader(device, code, length, shader);
    if (SUCCEEDED(result) && shader)
        ForgetShader(*shader);
    return result;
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
    vsSetShader = reinterpret_cast<VSSetShaderFn>(table[kVSSetShader]);
    omSetRenderTargets = reinterpret_cast<OMSetRenderTargetsFn>(table[kOMSetRenderTargets]);
    drawIndexed = reinterpret_cast<DrawIndexedFn>(table[kDrawIndexed]);
    draw = reinterpret_cast<DrawFn>(table[kDraw]);
    table[kDrawIndexed] = reinterpret_cast<void*>(&DrawIndexed);
    table[kDraw] = reinterpret_cast<void*>(&Draw);
    table[kPSSetShader] = reinterpret_cast<void*>(&PSSetShader);
    table[kVSSetShader] = reinterpret_cast<void*>(&VSSetShader);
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

bool CompileCode(const char* name, bool vertex, const char* source, const char* entry,
                 std::initializer_list<D3D_SHADER_MACRO> macros, ComPtr<ID3DBlob>& code)
{
    std::vector<D3D_SHADER_MACRO> defines(macros);
    defines.push_back({});
    ComPtr<ID3DBlob> errors;
    if (FAILED(shadercache::Compile(source, std::strlen(source), name, defines.data(), entry,
            vertex ? "vs_4_0" : "ps_4_0", &code, &errors)))
    {
        char line[96];
        std::snprintf(line, sizeof(line), "Could not compile the %s shader.", name);
        Write(line);
        if (errors)
            Write(static_cast<const char*>(errors->GetBufferPointer()));
        return false;
    }
    return true;
}

bool Add(const char* name, const Checksum& stock, bool vertex, const char* source, const char* entry,
         std::initializer_list<D3D_SHADER_MACRO> macros, const Checksum* alternate = nullptr)
{
    for (const auto& swap : swaps)
        if (swap.stock == &stock)
            return true;
    Swap swap{name, &stock, vertex, {}, alternate};
    if (!CompileCode(name, vertex, source, entry, macros, swap.code))
        return false;
    swaps.push_back(std::move(swap));
    return true;
}

bool Compile(const ShaderOptions& options)
{
    char edge[16], water[4], sky[4];
    std::snprintf(edge, sizeof(edge), "%.3f", options.live ? 0.5f : options.glowEdge);
    std::snprintf(water, sizeof(water), "%d", options.water);
    std::snprintf(sky, sizeof(sky), "%d", options.sky);
    bool compiled = true;
    if (options.live && !softerGlowCode)
        compiled &= CompileCode("softer light glow", false, sources::kGlow, "PixelMain",
            {{"SOFT", "1"}, {"EDGE", "1.0"}}, softerGlowCode);
    if (options.live || options.glowEdge > 0.0f)
        compiled &= Add("soft light glow", glowShader, false, sources::kGlow, "PixelMain", {{"SOFT", "1"}, {"EDGE", edge}}) &&
            Add("soft light glow vertex", glowVertexShader, true, sources::kGlow, "VertexMain", {{"SOFT", "1"}, {"EDGE", edge}});
    if (options.water > 0)
        compiled &= Add("water", waterShader, false, sources::kWater, "main", {{"WATER", water}}) &&
            Add("distant water", distantWaterShader, false, sources::kWater, "main",
                {{"WATER", water}, {"DISTANT_WATER", "1"}}) &&
            Add("water vertex", waterVertexShader, true, sources::kWater, "VertexMain", {{"WATER", water}, {"VERTEX", "1"}}) &&
            Add("standard water", tileWaterShader, false, sources::kWater, "main",
                {{"WATER", water}, {"STANDARD_GRID", "1"}}) &&
            Add("distant standard water", tileWaterLod1, false, sources::kWater, "main",
                {{"WATER", water}, {"STANDARD_GRID", "1"}, {"DISTANT_WATER", "1"}}, &tileWaterLod2) &&
            Add("standard water vertex", tileWaterVertexShader, true, sources::kWater, "VertexMain",
                {{"WATER", water}, {"VERTEX", "1"}, {"STANDARD_GRID", "1"}}, &tileWaterVertexLod1);
    if (options.sky > 0)
        compiled &= Add("sky", skyShader, false, sources::kSky, "PixelMain", {{"SKY", sky}}) &&
            Add("sky vertex", skyVertexShader, true, sources::kSky, "VertexMain", {{"SKY", sky}, {"VERTEX", "1"}}) &&
            Add("star", starShader, false, sources::kStars, "PixelMain", {{"STARS", "1"}}) &&
            Add("star vertex", starVertexShader, true, sources::kStars, "VertexMain", {{"STARS", "1"}, {"VERTEX", "1"}});
    if (options.live || options.precipitation > 0)
        compiled &= Add("precipitation vertex", precipitationShader, true, sources::kPrecipitation, "VertexMain",
            {{"PRECIPITATION", "1"}});
    // TODO: The game draws near ground with the 35 fastter_lod*sh* pixel shaders, not fastterrainshader. Terrain detail
    // and smoothing need translations of those, or the near and far ground no longer match. The game picks each patch's
    // permutation by square distance, so the terrain vertex shader must keep its square tier fades.
    if (options.live || options.terrain > 0)
        compiled &= Add("road", roadShader, false, sources::kRoad, "main", {{"ROAD", "1"}}) &&
            Add("dirt road", dirtRoadShader, false, sources::kRoad, "DirtMain", {{"ROAD", "1"}});
    if (options.fadeOcclusion)
        compiled &= Add("ambient occlusion", occlusionShader, false, sources::kAmbientOcclusion, "main", {{"AO", "1"}});
    if (options.live || options.hideClouds)
        compiled &= Add("soft cloud layer", softCloudShader, false, sources::kHidden, "main", {}) &&
            Add("cirrus cloud layer", cirrusShader, false, sources::kHidden, "main", {});
    return compiled;
}

// The startup compile job: its options, its result, and an event set when it is done. No event while no job is queued.
ShaderOptions queuedOptions{};
bool queuedResult{};
HANDLE queuedDone{};

bool CompileJob()
{
    jc2::SetLoadingProgress(-1, "Loading Shader Swaps");
    shadercache::counts = {};
    const ULONGLONG started = GetTickCount64();
    queuedResult = Compile(queuedOptions);
    char line[96];
    std::snprintf(line, sizeof(line), "Compiled the shader swaps in %.1f s.", (GetTickCount64() - started) / 1000.0);
    Write(line);
    shadercache::Report("Shader swap", &Write);
    SetEvent(queuedDone);
    return queuedResult;
}

bool Queue(const ShaderOptions& options, ShaderLog logger)
{
    logLine = logger;
    queuedOptions = options;
    queuedDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (queuedDone && jc2::QueueLoadingJob(jc2::LoadingPhase::Startup, "GraphicsOptions::CompileShaderSwaps", &CompileJob))
        return true;
    if (queuedDone)
        CloseHandle(queuedDone);
    queuedDone = nullptr;
    Write("Could not queue the shader swap compile. The swaps compile when the game creates its device.");
    return false;
}

bool Install(ID3D10Device* device, const ShaderOptions& options, const BYTE* image, ShaderLog logger)
{
    logLine = logger;
    gameImage = image;
    diagnosticLogging = options.diagnostics;
    if (diagnosticLogging)
        QueryPerformanceFrequency(&drawHookFrequency);
    if (!device || !options.Any())
        return false;
    if (queuedDone)
        WaitForSingleObject(queuedDone, INFINITE);
    if (queuedDone ? !queuedResult : !Compile(options))
        return false;
    auto** base = *reinterpret_cast<void***>(device);
    if (base == privateTable)
        return true;
    liveOptions = options;
    livePixels.clear();
    liveVertices.clear();
    glowPs = nullptr;
    glowVs = nullptr;
    roadPs.clear();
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
    char line[224];
    std::snprintf(line, sizeof(line),
        "Shader swaps installed: soft light glow fades over %.0f%% of each glow's radius, water %d, sky %d, flat cloud "
        "layers %s, scene depth %s, precipitation %d, road detail %d.",
        options.glowEdge * 100.0f, options.water, options.sky, options.hideClouds ? "hidden" : "kept",
        options.sceneDepth ? "kept" : "unused", options.precipitation, options.terrain);
    Write(line);
    return true;
}
}

bool QueueShaderCompile(const ShaderOptions& options, ShaderLog logger)
{
    return shaders::Queue(options, logger);
}

bool InstallShaderSwaps(ID3D10Device* device, const ShaderOptions& options, const BYTE* image, ShaderLog logger)
{
    return shaders::Install(device, options, image, logger);
}

void SetLiveShaderOptions(const ShaderOptions& options)
{
    shaders::liveOptions.glowEdge = options.glowEdge;
    shaders::liveOptions.hideClouds = options.hideClouds;
    shaders::liveOptions.precipitation = options.precipitation;
    shaders::liveOptions.terrain = options.terrain;
}

void BeginMotionFrame(bool capture)
{
    shaders::captureMotion = capture;
    shaders::motionReady = false;
}

ID3D10ShaderResourceView* SceneMotion(UINT width, UINT height)
{
    return shaders::motionReady && width == shaders::motionWidth && height == shaders::motionHeight ?
        shaders::motionView.Get() : nullptr;
}

ID3D10ShaderResourceView* SceneDepth()
{
    return shaders::depthView.Get();
}

void BeginSubmergedDepth(bool capture)
{
    auto& state = shaders::submerged;
    state.active = capture;
    state.bound.Reset();
    state.draws = state.best = 0;
}

ID3D10ShaderResourceView* SubmergedDepth()
{
    auto& state = shaders::submerged;
    static unsigned misses{};
    if (state.active && !state.best && ++misses == 60)
        shaders::Write("No full-size single-sample geometry depth after 60 frames. Keeping the native underwater surface.");
    if (state.best)
        misses = 0;
    state.active = false;
    state.bound.Reset();
    return state.best ? state.view.Get() : nullptr;
}

unsigned SceneDepthDraws()
{
    return shaders::depthDraws;
}

unsigned ShadowMapResolution()
{
    return shaders::shadowResolution.load(std::memory_order_relaxed);
}

void BeginShadowCasterFrame()
{
    auto& casters = shaders::shadowCasters;
    casters.recording = shaders::diagnosticLogging;
    if (casters.recording)
        for (auto& draws : casters.current)
            draws.clear();
}

void CountShadowCasterFrame(bool cameraStill)
{
    constexpr ULONGLONG kLogInterval = 60000;
    auto& casters = shaders::shadowCasters;
    if (!casters.recording)
        return;
    casters.recording = false;
    shaders::DrawHookTimer comparison(shaders::casterCompareCpu);
    ++casters.frames;
    if (cameraStill)
        ++casters.stillFrames;
    for (int cascade = 0; cascade < 3; ++cascade)
    {
        auto& now = casters.current[cascade];
        auto& before = casters.previous[cascade];
        // A cascade with no draws this frame kept its last shadow map, so the next drawn frame compares with that one.
        if (now.empty())
            continue;
        ++casters.drawn[cascade];
        casters.draws[cascade] += now.size();
        std::sort(now.begin(), now.end());
        if (!before.empty())
        {
            std::size_t i = 0, j = 0, changed = 0;
            while (i < now.size() && j < before.size())
            {
                if (now[i] == before[j])
                    ++i, ++j;
                else if (now[i] < before[j])
                    ++i, ++changed;
                else
                    ++j, ++changed;
            }
            changed += now.size() - i + before.size() - j;
            if (changed)
            {
                casters.changes[cascade] += changed;
                if (cameraStill)
                {
                    ++casters.stillChangedFrames[cascade];
                    casters.stillChanges[cascade] += changed;
                }
            }
        }
        std::swap(now, before);
        now.clear();
    }
    comparison.Stop();
    const ULONGLONG time = GetTickCount64();
    if (!casters.nextLog)
        casters.nextLog = time + kLogInterval;
    if (time < casters.nextLog)
        return;
    casters.nextLog = time + kLogInterval;
    const auto perFrame = [&](unsigned long long total, int cascade) {
        return casters.drawn[cascade] ? static_cast<double>(total) / casters.drawn[cascade] : 0.0;
    };
    if (casters.frames)
    {
        char line[192];
        std::snprintf(line, sizeof(line), "Indexed draws a frame over %u frames: colour %.0f, depth only %.0f, shadows "
            "near/middle/far %.0f/%.0f/%.0f.", casters.frames, static_cast<double>(casters.colourDraws) / casters.frames,
            static_cast<double>(casters.depthOnlyDraws) / casters.frames, perFrame(casters.draws[0], 0),
            perFrame(casters.draws[1], 1), perFrame(casters.draws[2], 2));
        shaders::Write(line);
        if (shaders::drawHookFrequency.QuadPart)
        {
            const double msPerTick = 1000.0 / shaders::drawHookFrequency.QuadPart / casters.frames;
            char cpu[256];
            std::snprintf(cpu, sizeof(cpu), "Render hook CPU over %u frames, ms per frame: DrawIndexed %.3f (including "
                "%.3f caster recording, %llu total calls), Draw %.3f (%llu total calls), shadow caster comparison %.3f.",
                casters.frames, shaders::indexedCpu.ticks * msPerTick, shaders::casterRecordCpu.ticks * msPerTick,
                shaders::indexedCpu.calls, shaders::drawCpu.ticks * msPerTick,
                shaders::drawCpu.calls, shaders::casterCompareCpu.ticks * msPerTick);
            shaders::Write(cpu);
        }
    }
    if (casters.draws[0] + casters.draws[1] + casters.draws[2])
    {
        char line[512];
        std::snprintf(line, sizeof(line),
            "Shadow casters over %u frames (%u with the camera still), near/middle/far cascade: drawn in %u/%u/%u "
            "frames, %.0f/%.0f/%.0f draws a frame, %.1f/%.1f/%.1f draws changed a frame; with the camera still "
            "%u/%u/%u frames changed by %llu/%llu/%llu draws.",
            casters.frames, casters.stillFrames, casters.drawn[0], casters.drawn[1], casters.drawn[2],
            perFrame(casters.draws[0], 0), perFrame(casters.draws[1], 1), perFrame(casters.draws[2], 2),
            perFrame(casters.changes[0], 0), perFrame(casters.changes[1], 1), perFrame(casters.changes[2], 2),
            casters.stillChangedFrames[0], casters.stillChangedFrames[1], casters.stillChangedFrames[2],
            casters.stillChanges[0], casters.stillChanges[1], casters.stillChanges[2]);
        shaders::Write(line);
    }
    casters.frames = casters.stillFrames = 0;
    casters.colourDraws = casters.depthOnlyDraws = 0;
    shaders::indexedCpu = shaders::drawCpu = shaders::casterRecordCpu = shaders::casterCompareCpu = {};
    for (int cascade = 0; cascade < 3; ++cascade)
    {
        casters.drawn[cascade] = casters.stillChangedFrames[cascade] = 0;
        casters.draws[cascade] = casters.changes[cascade] = casters.stillChanges[cascade] = 0;
    }
}
}
