// Renders the enhanced water and precipitation over synthetic terrain and the game's own terrain on WARP and checks the
// properties a player sees: waves taller offshore than near the shore, foam on the waterline, calm rivers, water that
// stays put as the camera walks, water colour that follows the light. With an output folder argument, also writes the
// images.
#include "../src/Plugin.cpp"
#include "../src/Device.cpp"
#include "../src/GpuTimer.cpp"
#include "../src/Scene.cpp"
#include "../src/World.cpp"
#include "../src/Wake.cpp"
#include "../src/Ocean.cpp"
#include "../src/Shaders.cpp"
#include "../src/WaterMap.cpp"
#include "../src/WaterTextures.cpp"
#include "../src/Lights.cpp"
#include <algorithm>
#include <map>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <deque>
#include <tuple>
#include <vector>

namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT kWidth = 960, kHeight = 540;
constexpr float kNear = 0.5f, kFarTerm = 1e-5f;

ComPtr<ID3D10Device1> device;
ComPtr<ID3D10SamplerState> wrap, clamp;

struct Float3
{
    float x, y, z;
};

Float3 operator-(Float3 a, Float3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Float3 operator+(Float3 a, Float3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Float3 operator*(Float3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Float3 Cross(Float3 a, Float3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Float3 Normalize(Float3 a) { return a * (1.0f / std::sqrt(Dot(a, a))); }

/// <summary>A test scene: camera, sun, sky, weather and a height field for the land and sea bed.</summary>
struct Shot
{
    const char* name;
    Float3 camera, forward;
    float fieldOfView;
    Float3 sun;
    Float3 sunColor, skyTop, skyHorizon;
    float wind, rain, snow, dust;
    double time;
    std::function<float(float, float)> height;
    float centreX, centreZ, extent;
    bool desert{};
    Float3 fogColor{0.01266372f, 0.2697079f, 0.6277983f};
    Float3 waterColor{0.01517524f, 0.09387587f, 0.124741f};
    // The world water map the shot draws with, or null to bake one from the height field.
    const graphics::watermap::Map* map{};
    // Wake constants in the layout of graphics::wake::Constants, or empty for no wake.
    std::vector<float> wake;
    // Grey boxes standing on the land, as their lowest and highest corners.
    std::vector<std::pair<Float3, Float3>> boxes;
    std::function<Float3(float, float)> albedo;
};

/// <summary>Row-vector view-projection matching the game: reversed depth, raw depth 0.5 / distance - 1e-5.</summary>
struct Lens
{
    float rows[4][4];
    float inverse[4][4];
    Float3 right, up, forward;
    float tanX, tanY;
};

bool Invert(const float (&m)[4][4], float (&out)[4][4])
{
    float a[4][8];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j)
            a[i][j] = j < 4 ? m[i][j] : (j - 4 == i ? 1.0f : 0.0f);
    for (int c = 0; c < 4; ++c)
    {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[pivot][c]))
                pivot = r;
        for (int j = 0; j < 8; ++j)
            std::swap(a[c][j], a[pivot][j]);
        if (std::fabs(a[c][c]) < 1e-12f)
            return false;
        const float d = a[c][c];
        for (int j = 0; j < 8; ++j)
            a[c][j] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != c)
            {
                const float f = a[r][c];
                for (int j = 0; j < 8; ++j)
                    a[r][j] -= f * a[c][j];
            }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            out[i][j] = a[i][j + 4];
    return true;
}

Lens MakeCamera(const Shot& setting)
{
    Lens camera{};
    camera.forward = Normalize(setting.forward);
    camera.right = Normalize(Cross({0, 1, 0}, camera.forward));
    camera.up = Cross(camera.forward, camera.right);
    camera.tanY = std::tan(setting.fieldOfView * 0.5f * 0.0174533f);
    camera.tanX = camera.tanY * kWidth / kHeight;
    const float c[3]{setting.camera.x, setting.camera.y, setting.camera.z};
    const float world[3][3]{{camera.right.x, camera.right.y, camera.right.z}, {camera.up.x, camera.up.y, camera.up.z},
        {camera.forward.x, camera.forward.y, camera.forward.z}};
    for (int i = 0; i < 3; ++i)
    {
        camera.rows[i][0] = world[0][i] / camera.tanX;
        camera.rows[i][1] = world[1][i] / camera.tanY;
        camera.rows[i][2] = -kFarTerm * world[2][i];
        camera.rows[i][3] = world[2][i];
    }
    const float x = world[0][0] * c[0] + world[0][1] * c[1] + world[0][2] * c[2];
    const float y = world[1][0] * c[0] + world[1][1] * c[1] + world[1][2] * c[2];
    const float z = world[2][0] * c[0] + world[2][1] * c[1] + world[2][2] * c[2];
    camera.rows[3][0] = -x / camera.tanX;
    camera.rows[3][1] = -y / camera.tanY;
    camera.rows[3][2] = kFarTerm * z + kNear;
    camera.rows[3][3] = -z;
    Invert(camera.rows, camera.inverse);
    return camera;
}

ComPtr<ID3DBlob> Compile(const char* source, const char* entry, const char* profile, std::initializer_list<D3D_SHADER_MACRO> macros)
{
    std::vector<D3D_SHADER_MACRO> list(macros);
    list.push_back({nullptr, nullptr});
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "Showcase", list.data(), nullptr, entry, profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        std::printf("  %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed");
        return nullptr;
    }
    return code;
}

ComPtr<ID3D10Buffer> Constants(const void* data, size_t bytes)
{
    std::vector<std::uint8_t> padded((bytes + 15) / 16 * 16 + 16);
    std::memcpy(padded.data(), data, bytes);
    const D3D10_BUFFER_DESC desc{static_cast<UINT>(padded.size()), D3D10_USAGE_DEFAULT, D3D10_BIND_CONSTANT_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA init{padded.data(), 0, 0};
    ComPtr<ID3D10Buffer> buffer;
    device->CreateBuffer(&desc, &init, &buffer);
    return buffer;
}

/// <summary>Wake constants for every source from trails laid end to end, the sources without a trail empty.</summary>
std::vector<float> WakeSet(std::vector<float> trails)
{
    trails.resize(sizeof(graphics::wake::Set) / 4);
    return trails;
}

ComPtr<ID3D10Buffer> Constants(const std::vector<float>& values)
{
    return Constants(values.data(), values.size() * 4);
}

std::uint16_t Half(float value)
{
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const std::uint32_t sign = (bits >> 16) & 0x8000, exponent = (bits >> 23) & 0xFF, mantissa = bits & 0x7FFFFF;
    return static_cast<std::uint16_t>(exponent < 113 ? sign : sign | ((std::min(exponent, 142u) - 112) << 10) | (mantissa >> 13));
}

/// <summary>A 256 x 256 tiling texture with mips, from a function of texel coordinates 0 to 1.</summary>
ComPtr<ID3D10ShaderResourceView> Texture(const std::function<void(float, float, float*)>& texel)
{
    constexpr UINT size = 256;
    std::vector<std::uint16_t> texels(size * size * 4);
    for (UINT y = 0; y < size; ++y)
        for (UINT x = 0; x < size; ++x)
        {
            float value[4]{};
            texel((x + 0.5f) / size, (y + 0.5f) / size, value);
            for (int c = 0; c < 4; ++c)
                texels[(y * size + x) * 4 + c] = Half(value[c]);
        }
    const D3D10_TEXTURE2D_DESC desc{size, size, 0, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE | D3D10_BIND_RENDER_TARGET, 0, D3D10_RESOURCE_MISC_GENERATE_MIPS};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> view;
    device->CreateTexture2D(&desc, nullptr, &texture);
    device->UpdateSubresource(texture.Get(), 0, nullptr, texels.data(), size * 8, 0);
    device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    device->GenerateMips(view.Get());
    return view;
}

// Tiling sum of sines with whole-number frequencies: height, and its slope in x and y.
void Waves(float u, float v, int seed, float& height, float& dx, float& dy)
{
    height = dx = dy = 0.0f;
    for (int i = 0; i < 12; ++i)
    {
        const float fx = static_cast<float>((i * 7 + seed * 3) % 9 + 1) * (i % 2 ? 1.0f : -1.0f);
        const float fy = static_cast<float>((i * 5 + seed) % 8 + 1);
        const float a = 1.0f / (std::fabs(fx) + fy);
        const float phase = 6.2831853f * (fx * u + fy * v) + i * 1.7f + seed;
        height += a * std::sin(phase);
        dx += a * fx * std::cos(phase);
        dy += a * fy * std::cos(phase);
    }
}

struct Target
{
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10RenderTargetView> target;
    ComPtr<ID3D10ShaderResourceView> view;
};

Target MakeTarget(DXGI_FORMAT format)
{
    Target target;
    const D3D10_TEXTURE2D_DESC desc{kWidth, kHeight, 1, 1, format, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE, 0, 0};
    device->CreateTexture2D(&desc, nullptr, &target.texture);
    device->CreateRenderTargetView(target.texture.Get(), nullptr, &target.target);
    device->CreateShaderResourceView(target.texture.Get(), nullptr, &target.view);
    return target;
}

std::vector<float> Read(ID3D10Texture2D* texture)
{
    D3D10_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D10Texture2D> staging;
    device->CreateTexture2D(&desc, nullptr, &staging);
    device->CopyResource(staging.Get(), texture);
    D3D10_MAPPED_TEXTURE2D mapped{};
    std::vector<float> values;
    if (FAILED(staging->Map(0, D3D10_MAP_READ, 0, &mapped)))
        return values;
    const UINT channels = desc.Format == DXGI_FORMAT_R32_FLOAT ? 1 : 4;
    values.resize(static_cast<size_t>(desc.Width) * desc.Height * channels);
    for (UINT y = 0; y < desc.Height; ++y)
        std::memcpy(&values[static_cast<size_t>(y) * desc.Width * channels],
            static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch, desc.Width * channels * 4);
    staging->Unmap(0);
    return values;
}

void WriteImage(const std::string& path, const std::vector<float>& rgba, UINT width = kWidth)
{
    const int rowBytes = (width * 3 + 3) & ~3;
    const int size = 54 + rowBytes * kHeight;
    std::vector<std::uint8_t> file(size);
    auto put = [&](int offset, std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i)
            file[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    };
    file[0] = 'B', file[1] = 'M';
    put(2, size, 4), put(10, 54, 4), put(14, 40, 4), put(18, width, 4), put(22, kHeight, 4), put(26, 1, 2), put(28, 24, 2);
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < width; ++x)
        {
            const float* p = &rgba[(static_cast<size_t>(kHeight - 1 - y) * width + x) * 4];
            for (int c = 0; c < 3; ++c)
            {
                // ACES filmic fit at a fixed exposure.
                const float v = std::max(p[2 - c], 0.0f) * 0.6f;
                const float mapped = std::clamp((v * (2.51f * v + 0.03f)) / (v * (2.43f * v + 0.59f) + 0.14f), 0.0f, 1.0f);
                file[54 + y * rowBytes + x * 3 + c] = static_cast<std::uint8_t>(std::pow(mapped, 1.0f / 2.2f) * 255.0f + 0.5f);
            }
        }
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), file.size());
}

constexpr char kWorldShaders[] = R"(
cbuffer Camera : register(b0)
{
    float4 rows[4];
    float4 mirror;     // x: 1 to mirror about the plane y = mirror.y.
    float4 axes[3];    // Lens right, up, forward.
    float4 lens;       // tan of the half field of view in x and y, target size.
    float4 sun;
    float4 sunColor;
    float4 skyTop;
    float4 skyHorizon;
};

struct Land
{
    float4 position : SV_Position;
    float3 color : COLOR0;
    float height : TEXCOORD0;
};

Land LandVs(float3 position : POSITION, float3 color : COLOR0)
{
    float3 p = position;
    if (mirror.x > 0.0)
        p.y = 2.0 * mirror.y - p.y;
    Land land;
    land.position = p.x * rows[0] + p.y * rows[1] + p.z * rows[2] + rows[3];
    land.color = color;
    land.height = position.y - mirror.y;
    return land;
}

float4 LandPs(Land land) : SV_Target
{
    if (mirror.x > 0.0 && land.height < 0.0)
        discard;
    return float4(land.color, 1.0);
}

float4 SkyVs(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float3 Sky(float3 ray)
{
    float up = saturate(ray.y);
    float3 color = lerp(skyHorizon.rgb, skyTop.rgb, pow(up, 0.5));
    float toSun = saturate(dot(ray, sun.xyz));
    color += sunColor.rgb * (pow(toSun, 600.0) * 20.0 + pow(toSun, 12.0) * 0.25);
    return ray.y < 0.0 ? skyHorizon.rgb * 0.8 : color;
}

float4 SkyPs(float4 position : SV_Position) : SV_Target
{
    float2 ndc = position.xy / lens.zw * float2(2, -2) + float2(-1, 1);
    float3 ray = normalize(axes[0].xyz * ndc.x * lens.x + axes[1].xyz * ndc.y * lens.y + axes[2].xyz);
    if (mirror.x > 0.0)
        ray.y = -ray.y;
    return float4(Sky(ray), 0.0);
}

// Linear distance along the camera axis from the reversed hardware depth.
Texture2D<float> hardware : register(t0);
float LinearPs(float4 position : SV_Position) : SV_Target
{
    return 1.0 / (hardware.Load(int3(position.xy, 0)) * 2.0 + 2e-5);
}

float CopyPs(float4 position : SV_Position) : SV_Target
{
    return hardware.Load(int3(position.xy, 0));
}

float4 MaskPs(float4 position : SV_Position) : SV_Target
{
    return 1.0;
}
)";

/// <summary>Lens constants for the world shaders.</summary>
std::vector<float> WorldConstants(const Shot& setting, const Lens& camera, bool mirrored, float water)
{
    std::vector<float> values;
    for (auto& row : camera.rows)
        values.insert(values.end(), row, row + 4);
    values.insert(values.end(), {mirrored ? 1.0f : 0.0f, water, 0, 0});
    for (const auto& axis : {camera.right, camera.up, camera.forward})
        values.insert(values.end(), {axis.x, axis.y, axis.z, 0});
    values.insert(values.end(), {camera.tanX, camera.tanY, static_cast<float>(kWidth), static_cast<float>(kHeight)});
    const auto sun = Normalize(setting.sun);
    values.insert(values.end(), {sun.x, sun.y, sun.z, 0, setting.sunColor.x, setting.sunColor.y, setting.sunColor.z, 0,
        setting.skyTop.x, setting.skyTop.y, setting.skyTop.z, 0, setting.skyHorizon.x, setting.skyHorizon.y,
        setting.skyHorizon.z, 0});
    return values;
}

struct Pipeline
{
    ComPtr<ID3D10VertexShader> landVs, skyVs, waterVs;
    ComPtr<ID3D10PixelShader> landPs, skyPs, linearPs, copyPs, maskPs, waterPs;
    ComPtr<ID3D10InputLayout> landLayout, waterLayout;
    ComPtr<ID3D10DepthStencilState> depthTest, noDepth;
    ComPtr<ID3D10RasterizerState> raster;
    ComPtr<ID3D10ShaderResourceView> waveNormals, detailNormals, rippleNormals, foam, caustics;
    ComPtr<ID3DBlob> waterVsCode;
};

Pipeline pipeline;

bool CreatePipeline()
{
    const auto landVs = Compile(kWorldShaders, "LandVs", "vs_4_0", {});
    const auto skyVs = Compile(kWorldShaders, "SkyVs", "vs_4_0", {});
    const auto landPs = Compile(kWorldShaders, "LandPs", "ps_4_0", {});
    const auto skyPs = Compile(kWorldShaders, "SkyPs", "ps_4_0", {});
    const auto linearPs = Compile(kWorldShaders, "LinearPs", "ps_4_0", {});
    const auto maskPs = Compile(kWorldShaders, "MaskPs", "ps_4_0", {});
    const auto copyPs = Compile(kWorldShaders, "CopyPs", "ps_4_0", {});
    pipeline.waterVsCode = Compile(graphics::sources::kWater, "VertexMain", "vs_4_0", {{"WATER", "2"}, {"VERTEX", "1"}});
    const auto waterPs = Compile(graphics::sources::kWater, "main", "ps_4_0", {{"WATER", "2"}});
    if (!landVs || !skyVs || !landPs || !skyPs || !linearPs || !maskPs || !pipeline.waterVsCode || !waterPs)
        return false;
    const D3D10_INPUT_ELEMENT_DESC land[]{{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    const D3D10_INPUT_ELEMENT_DESC water[]{{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    D3D10_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = TRUE;
    depth.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc = D3D10_COMPARISON_GREATER_EQUAL;
    D3D10_DEPTH_STENCIL_DESC none{};
    D3D10_RASTERIZER_DESC raster{};
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    if (FAILED(device->CreateVertexShader(landVs->GetBufferPointer(), landVs->GetBufferSize(), &pipeline.landVs)) ||
        FAILED(device->CreateVertexShader(skyVs->GetBufferPointer(), skyVs->GetBufferSize(), &pipeline.skyVs)) ||
        FAILED(device->CreateVertexShader(pipeline.waterVsCode->GetBufferPointer(), pipeline.waterVsCode->GetBufferSize(),
            &pipeline.waterVs)) ||
        FAILED(device->CreatePixelShader(landPs->GetBufferPointer(), landPs->GetBufferSize(), &pipeline.landPs)) ||
        FAILED(device->CreatePixelShader(skyPs->GetBufferPointer(), skyPs->GetBufferSize(), &pipeline.skyPs)) ||
        FAILED(device->CreatePixelShader(linearPs->GetBufferPointer(), linearPs->GetBufferSize(), &pipeline.linearPs)) ||
        FAILED(device->CreatePixelShader(maskPs->GetBufferPointer(), maskPs->GetBufferSize(), &pipeline.maskPs)) ||
        !copyPs || FAILED(device->CreatePixelShader(copyPs->GetBufferPointer(), copyPs->GetBufferSize(), &pipeline.copyPs)) ||
        FAILED(device->CreatePixelShader(waterPs->GetBufferPointer(), waterPs->GetBufferSize(), &pipeline.waterPs)) ||
        FAILED(device->CreateInputLayout(land, 2, landVs->GetBufferPointer(), landVs->GetBufferSize(), &pipeline.landLayout)) ||
        FAILED(device->CreateInputLayout(water, 1, pipeline.waterVsCode->GetBufferPointer(), pipeline.waterVsCode->GetBufferSize(),
            &pipeline.waterLayout)) ||
        FAILED(device->CreateDepthStencilState(&depth, &pipeline.depthTest)) ||
        FAILED(device->CreateDepthStencilState(&none, &pipeline.noDepth)) ||
        FAILED(device->CreateRasterizerState(&raster, &pipeline.raster)))
        return false;
    // Stand-ins for the game's water textures: small slopes in its normal map units, foam in y, caustics in w.
    pipeline.waveNormals = Texture([](float u, float v, float* out) {
        float h, dx, dy;
        Waves(u, v, 1, h, dx, dy);
        out[0] = dx * 0.0025f, out[1] = dy * 0.0025f;
    });
    pipeline.detailNormals = Texture([](float u, float v, float* out) {
        float h, dx, dy;
        Waves(u, v, 2, h, dx, dy);
        out[0] = dx * 0.08f, out[1] = dy * 0.08f;
    });
    pipeline.rippleNormals = Texture([](float u, float v, float* out) {
        float h, dx, dy;
        Waves(u, v, 3, h, dx, dy);
        out[0] = dx * 0.1f, out[1] = dy * 0.1f;
    });
    pipeline.foam = Texture([](float u, float v, float* out) {
        float a, b, dx, dy;
        Waves(u, v, 4, a, dx, dy);
        Waves(u * 3.0f, v * 3.0f, 5, b, dx, dy);
        out[1] = std::clamp(0.5f + a * 0.9f + b * 0.5f, 0.0f, 1.0f);
    });
    pipeline.caustics = Texture([](float u, float v, float* out) {
        float h, dx, dy;
        Waves(u, v, 6, h, dx, dy);
        out[3] = std::clamp(0.5f - std::fabs(h) * 1.5f, 0.0f, 1.0f);
    });
    return true;
}

/// <summary>Land mesh over the setting's square, coloured and lit on the CPU.</summary>
void DrawLand(const Shot& setting)
{
    constexpr int kSide = 320;
    std::vector<float> vertices;
    vertices.reserve(kSide * kSide * 6);
    const auto sun = Normalize(setting.sun);
    const float step = setting.extent * 2.0f / (kSide - 1);
    for (int j = 0; j < kSide; ++j)
        for (int i = 0; i < kSide; ++i)
        {
            // Denser near the camera: squared spacing from the middle.
            const float u = (i / float(kSide - 1)) * 2.0f - 1.0f, v = (j / float(kSide - 1)) * 2.0f - 1.0f;
            const float x = setting.centreX + u * std::fabs(u) * setting.extent;
            const float z = setting.centreZ + v * std::fabs(v) * setting.extent;
            const float h = setting.height(x, z);
            const float e = std::max(step * 0.05f, 0.25f);
            const Float3 normal = Normalize({setting.height(x - e, z) - setting.height(x + e, z), 2.0f * e,
                setting.height(x, z - e) - setting.height(x, z + e)});
            const float slope = 1.0f - normal.y;
            Float3 albedo = h < 202.5f || setting.desert ? Float3{0.55f, 0.48f, 0.36f} : Float3{0.18f, 0.28f, 0.1f};
            if (slope > 0.25f)
                albedo = {0.3f, 0.28f, 0.26f};
            if (setting.albedo)
                albedo = setting.albedo(x, z);
            if (h < 200.0f)
                albedo = albedo * 0.7f;
            const float light = std::max(Dot(normal, sun), 0.0f);
            const Float3 color{albedo.x * (setting.sunColor.x * light * 0.5f + setting.skyHorizon.x * 0.5f),
                albedo.y * (setting.sunColor.y * light * 0.5f + setting.skyHorizon.y * 0.5f),
                albedo.z * (setting.sunColor.z * light * 0.5f + setting.skyHorizon.z * 0.5f)};
            vertices.insert(vertices.end(), {x, h, z, color.x, color.y, color.z});
        }
    std::vector<std::uint32_t> indices;
    for (int j = 0; j + 1 < kSide; ++j)
        for (int i = 0; i + 1 < kSide; ++i)
        {
            const std::uint32_t a = j * kSide + i;
            indices.insert(indices.end(), {a, a + 1, a + kSide, a + 1, a + kSide + 1, a + kSide});
        }
    // Each box face is lit by its own normal; the culling state draws both windings.
    for (const auto& [low, high] : setting.boxes)
    {
        const Float3 corner[2]{low, high};
        for (int axis = 0; axis < 3; ++axis)
            for (int side = 0; side < 2; ++side)
            {
                Float3 normal{};
                (axis == 0 ? normal.x : axis == 1 ? normal.y : normal.z) = side ? 1.0f : -1.0f;
                const float light = std::max(Dot(normal, sun), 0.0f);
                const Float3 color{0.45f * (setting.sunColor.x * light * 0.5f + setting.skyHorizon.x * 0.5f),
                    0.45f * (setting.sunColor.y * light * 0.5f + setting.skyHorizon.y * 0.5f),
                    0.45f * (setting.sunColor.z * light * 0.5f + setting.skyHorizon.z * 0.5f)};
                const auto first = static_cast<std::uint32_t>(vertices.size() / 6);
                for (int k = 0; k < 4; ++k)
                {
                    const int a = k & 1, b = (k >> 1) & 1;
                    float p[3];
                    p[axis] = axis == 0 ? corner[side].x : axis == 1 ? corner[side].y : corner[side].z;
                    p[(axis + 1) % 3] = (axis + 1) % 3 == 0 ? corner[a].x : (axis + 1) % 3 == 1 ? corner[a].y : corner[a].z;
                    p[(axis + 2) % 3] = (axis + 2) % 3 == 0 ? corner[b].x : (axis + 2) % 3 == 1 ? corner[b].y : corner[b].z;
                    vertices.insert(vertices.end(), {p[0], p[1], p[2], color.x, color.y, color.z});
                }
                indices.insert(indices.end(), {first, first + 1, first + 2, first + 1, first + 3, first + 2});
            }
    }
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(vertices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_BUFFER_DESC ibDesc{static_cast<UINT>(indices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_INDEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{vertices.data(), 0, 0}, ibData{indices.data(), 0, 0};
    ComPtr<ID3D10Buffer> vb, ib;
    device->CreateBuffer(&vbDesc, &vbData, &vb);
    device->CreateBuffer(&ibDesc, &ibData, &ib);
    const UINT stride = 24, offset = 0;
    ID3D10Buffer* buffer = vb.Get();
    device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    device->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    device->IASetInputLayout(pipeline.landLayout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(pipeline.landVs.Get());
    device->PSSetShader(pipeline.landPs.Get());
    device->DrawIndexed(static_cast<UINT>(indices.size()), 0, 0);
}

void DrawSky()
{
    device->IASetInputLayout(nullptr);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(pipeline.skyVs.Get());
    device->PSSetShader(pipeline.skyPs.Get());
    device->Draw(3, 0);
}

/// <summary>Everything the water draw needs for one setting.</summary>
struct Frame
{
    Lens camera;
    Target color, reflection, copy, linear;
    Target hardware;
    ComPtr<ID3D10Texture2D> depth;
    ComPtr<ID3D10DepthStencilView> depthView;
    ComPtr<ID3D10ShaderResourceView> depthRead, depthCopyView;
    std::vector<ComPtr<ID3D10Buffer>> vertexConstants, pixelConstants;
};

constexpr float kWater = 200.0f;

void Bind(UINT slot, ID3D10Buffer* buffer, bool vertex)
{
    if (vertex)
        device->VSSetConstantBuffers(slot, 1, &buffer);
    else
        device->PSSetConstantBuffers(slot, 1, &buffer);
}

/// <summary>Publishes the shot's world water map, baking one from its height field when it brings none.</summary>
/// <remarks>Bakes again only when the shot's name changes.</remarks>
void UseMap(const Shot& setting)
{
    using namespace graphics::watermap;
    static std::string current;
    static Map fromHeight;
    const std::string key = setting.map ? "game" : setting.name;
    if (key == current)
        return;
    current = key;
    if (setting.map)
    {
        Publish(*setting.map);
        return;
    }
    std::vector<float> bed(static_cast<size_t>(kSize) * kSize);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x)
            bed[static_cast<size_t>(y) * kSize + x] = setting.height(kOrigin + (x + 0.5f) * kTexel, kOrigin + (y + 0.5f) * kTexel);
    Derive(bed, fromHeight);
    Publish(fromHeight);
}

/// <summary>Renders the sky and land, the planar reflection and the depth copies, and fills the water constants.</summary>
Frame Prepare(const Shot& setting)
{
    UseMap(setting);
    Frame frame;
    frame.camera = MakeCamera(setting);
    frame.color = MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT);
    frame.reflection = MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT);
    frame.copy = MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT);
    frame.linear = MakeTarget(DXGI_FORMAT_R32_FLOAT);
    const D3D10_TEXTURE2D_DESC depthDesc{kWidth, kHeight, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_DEPTH_STENCIL | D3D10_BIND_SHADER_RESOURCE, 0, 0};
    device->CreateTexture2D(&depthDesc, nullptr, &frame.depth);
    D3D10_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D10_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(frame.depth.Get(), &dsv, &frame.depthView);
    D3D10_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(frame.depth.Get(), &srv, &frame.depthRead);
    frame.hardware = MakeTarget(DXGI_FORMAT_R32_FLOAT);
    frame.depthCopyView = frame.hardware.view;

    const D3D10_VIEWPORT viewport{0, 0, kWidth, kHeight, 0.0f, 1.0f};
    device->RSSetViewports(1, &viewport);
    device->RSSetState(pipeline.raster.Get());
    ID3D10SamplerState* samplers[16];
    for (int i = 0; i < 16; ++i)
        samplers[i] = (i == 1 || i == 5 || i == 7) ? clamp.Get() : wrap.Get();
    device->PSSetSamplers(0, 16, samplers);
    device->VSSetSamplers(0, 16, samplers);
    const float black[4]{};
    for (bool mirrored : {true, false})
    {
        auto& target = mirrored ? frame.reflection : frame.color;
        ID3D10RenderTargetView* rtv = target.target.Get();
        device->ClearRenderTargetView(rtv, black);
        device->ClearDepthStencilView(frame.depthView.Get(), D3D10_CLEAR_DEPTH, 0.0f, 0);
        device->OMSetRenderTargets(1, &rtv, frame.depthView.Get());
        device->OMSetDepthStencilState(pipeline.depthTest.Get(), 0);
        const auto world = Constants(WorldConstants(setting, frame.camera, mirrored, kWater));
        Bind(0, world.Get(), true);
        Bind(0, world.Get(), false);
        DrawSky();
        DrawLand(setting);
    }
    device->OMSetRenderTargets(0, nullptr, nullptr);
    device->CopyResource(frame.copy.texture.Get(), frame.color.texture.Get());
    // The hardware depth copy the water reads, and linear depth for the scene filters.
    device->OMSetDepthStencilState(pipeline.noDepth.Get(), 0);
    device->IASetInputLayout(nullptr);
    device->VSSetShader(pipeline.skyVs.Get());
    ID3D10ShaderResourceView* hardware = frame.depthRead.Get();
    device->PSSetShaderResources(0, 1, &hardware);
    for (const auto& [target, shader] : {std::pair{frame.hardware.target.Get(), pipeline.copyPs.Get()},
             std::pair{frame.linear.target.Get(), pipeline.linearPs.Get()}})
    {
        ID3D10RenderTargetView* rtv = target;
        device->OMSetRenderTargets(1, &rtv, nullptr);
        device->PSSetShader(shader);
        device->Draw(3, 0);
    }
    ID3D10ShaderResourceView* noView{};
    device->PSSetShaderResources(0, 1, &noView);
    device->OMSetRenderTargets(0, nullptr, nullptr);

    // Water constants in the game's layouts.
    const auto& c = frame.camera;
    const auto sun = Normalize(setting.sun);
    std::vector<float> vertexGlobals(14 * 4);
    for (int i = 0; i < 4; ++i)
        std::copy(c.rows[i], c.rows[i] + 4, &vertexGlobals[i * 4]);
    vertexGlobals[16] = setting.camera.x, vertexGlobals[17] = setting.camera.y, vertexGlobals[18] = setting.camera.z;
    std::vector<float> mirror{sun.x, sun.y, sun.z, 0};
    for (int i = 0; i < 4; ++i)
    {
        // Rows for world x, y (up), z and 1 map to the projected reflection coordinates.
        const float* r = c.rows[i];
        mirror.insert(mirror.end(), {0.5f * r[0] + 0.5f * r[3], -0.5f * r[1] + 0.5f * r[3], 0.0f, r[3]});
    }
    const std::vector<float> vertexWaves{setting.camera.x, setting.camera.z, setting.camera.y, 1.0f / 40.0f, 0, 1, 0, 0,
        -0.01f, 1, 0, 0.05f, 0, 0, 0, 0};
    const std::vector<float> world{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, kWater};
    std::vector<float> globals{0, 30, 28.14345f, 1, 2.165606f, 2.454581f, 2.243836f, 1.99998f, 1, 1, 1, -5.0001E-06f,
        setting.sunColor.x, setting.sunColor.y, setting.sunColor.z, 1, -sun.x, -sun.y, -sun.z, 1, setting.camera.x,
        setting.camera.y, setting.camera.z, 1, -0.6829226f, 0.09611977f, 0.7241393f, 1, 12196, 244.7525f, -9180, 0, 0.25f,
        64, 1.0f / kWidth, 1.0f / kHeight, 1, 0, 0.9f, 0.1f, setting.skyHorizon.x * 0.05f, setting.skyHorizon.y * 0.05f,
        setting.skyHorizon.z * 0.05f, 0.15f, 0.5674564f, 0.4832467f, 0.2929851f, 1, 0.5707276f, 0.5737008f, 0.3354715f,
        0.0004882812f, setting.fogColor.x, setting.fogColor.y, setting.fogColor.z, 0.001f, setting.waterColor.x,
        setting.waterColor.y, setting.waterColor.z, 0.3f};
    const float spec = 4.1556f / std::max(setting.sunColor.y, 1e-3f);
    std::vector<float> material{setting.sunColor.x * spec * 0.2f, setting.sunColor.y * spec * 0.2f,
        setting.sunColor.z * spec * 0.2f, 256, 2, 2E-05f, 0.24f, 0.045f, sun.x, sun.y, sun.z, 0};
    for (int i = 0; i < 4; ++i)
        material.insert(material.end(), c.inverse[i], c.inverse[i] + 4);
    const std::vector<float> pixelWaves{0.019531f, 1, -1.6184f, -1.2138f, -0.010526f, 1.0526f, 0.05f, 0.025f, 0, 0.0097656f,
        0.0036316f, 0};
    graphics::ocean::Sea sea;
    // Settle the wind: the sea eases to it over 20 s.
    for (double t = setting.time - 120.0; t <= setting.time; t += 0.5)
        sea.Update(t, {setting.wind, {0.8f, 0.6f}, setting.rain, setting.snow});
    graphics::ocean::Constants ocean;
    sea.Fill(ocean);
    const auto materialBuffer = Constants(material);
    const auto oceanBuffer = Constants(&ocean, sizeof(ocean));
    frame.vertexConstants = {Constants(vertexGlobals), Constants(mirror), Constants(vertexWaves), Constants(world),
        materialBuffer, Constants(std::vector<float>(4)), oceanBuffer};
    frame.pixelConstants = {Constants(globals), materialBuffer, Constants(pixelWaves), nullptr, nullptr,
        Constants(WakeSet(setting.wake)), oceanBuffer};
    return frame;
}

// The water texture pack the shots draw with.
std::unique_ptr<graphics::water::TextureSet> waterPack;

void ShowcaseLog(const char* message);

/// <summary>Enhanced water shaders created through the hooked device, the way the game gets them.</summary>
struct GameWater
{
    ComPtr<ID3D10VertexShader> vs;
    ComPtr<ID3D10PixelShader> ps;
} gameWater;

/// <summary>Installs the shader swaps on the device and creates the water pair from stand-in stock shaders.</summary>
/// <remarks>The vertex shader is created twice, as the game does, and the first is drawn with. The game path loads
/// the pack from folder.</remarks>
bool InstallGameWater(const std::filesystem::path& folder)
{
    const char source[] = "float4 StockVs(float4 p : POSITION) : SV_Position { return p; }\n"
                          "float4 StockPs() : SV_Target { return 1.0; }\n";
    const auto vertex = Compile(source, "StockVs", "vs_4_0", {}), pixel = Compile(source, "StockPs", "ps_4_0", {});
    if (!vertex || !pixel)
        return false;
    std::memcpy(graphics::shaders::waterVertexShader.bytes, static_cast<BYTE*>(vertex->GetBufferPointer()) + 4, 16);
    std::memcpy(graphics::shaders::waterShader.bytes, static_cast<BYTE*>(pixel->GetBufferPointer()) + 4, 16);
    if (!graphics::InstallShaderSwaps(device.Get(), {0.0f, 2, 0, false}, nullptr, &ShowcaseLog))
        return false;
    graphics::water::baseFolder = folder;
    ComPtr<ID3D10VertexShader> second;
    device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), &gameWater.vs);
    device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), &second);
    device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), &gameWater.ps);
    return gameWater.vs && gameWater.ps && graphics::shaders::waterVs.size() == 2;
}

/// <summary>Binds what the water draw reads. game binds only what the game itself binds and leaves the rest, the
/// sea, the pack textures and the world water map, to the shader swaps' draw hook.</summary>
void BindWater(Frame& frame, bool game = false)
{
    for (UINT i = 0; i < frame.vertexConstants.size(); ++i)
        if (!game || i < 4)
            Bind(i, frame.vertexConstants[i].Get(), true);
    for (UINT i = 0; i < frame.pixelConstants.size(); ++i)
        if (!game || i < 3)
            Bind(i, frame.pixelConstants[i].Get(), false);
    ID3D10ShaderResourceView* zero{};
    ID3D10ShaderResourceView* vertexViews[8]{zero, zero, zero, zero, zero, zero, zero,
        game ? zero : frame.depthCopyView.Get()};
    device->VSSetShaderResources(0, 8, vertexViews);
    ID3D10ShaderResourceView* pixelViews[12]{nullptr, frame.reflection.view.Get(), pipeline.caustics.Get(), nullptr, nullptr,
        frame.copy.view.Get(), pipeline.foam.Get(), frame.depthCopyView.Get(), nullptr, pipeline.waveNormals.Get(),
        pipeline.detailNormals.Get(), pipeline.rippleNormals.Get()};
    device->PSSetShaderResources(0, 12, pixelViews);
    if (game)
        return;
    waterPack->Bind(device.Get());
    graphics::watermap::Bind(device.Get());
    ID3D10ShaderResourceView* distance = frame.linear.view.Get();
    device->PSSetShaderResources(23, 1, &distance);
}

void UnbindViews()
{
    ID3D10ShaderResourceView* none[25]{};
    device->VSSetShaderResources(0, 25, none);
    device->PSSetShaderResources(0, 25, none);
}

/// <summary>Grid of water vertices around the camera, dense near it and reaching kReach metres.</summary>
void DrawWaterGrid(const Shot& setting)
{
    constexpr int kSide = 512;
    constexpr float kReach = 6000.0f;
    static ComPtr<ID3D10Buffer> vb, ib;
    static UINT indexCount{};
    static Float3 builtAt{1e9f, 0, 0};
    if (!vb || builtAt.x != setting.camera.x || builtAt.z != setting.camera.z)
    {
        builtAt = setting.camera;
        std::vector<float> vertices;
        for (int j = 0; j < kSide; ++j)
            for (int i = 0; i < kSide; ++i)
            {
                const float u = (i / float(kSide - 1)) * 2.0f - 1.0f, v = (j / float(kSide - 1)) * 2.0f - 1.0f;
                vertices.push_back(setting.camera.x + u * u * u * u * u * kReach * 0.5f + u * 60.0f);
                vertices.push_back(setting.camera.z + v * v * v * v * v * kReach * 0.5f + v * 60.0f);
            }
        std::vector<std::uint32_t> indices;
        for (int j = 0; j + 1 < kSide; ++j)
            for (int i = 0; i + 1 < kSide; ++i)
            {
                const std::uint32_t a = j * kSide + i;
                indices.insert(indices.end(), {a, a + 1, a + kSide, a + 1, a + kSide + 1, a + kSide});
            }
        indexCount = static_cast<UINT>(indices.size());
        const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(vertices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
        const D3D10_BUFFER_DESC ibDesc{static_cast<UINT>(indices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_INDEX_BUFFER, 0, 0};
        const D3D10_SUBRESOURCE_DATA vbData{vertices.data(), 0, 0}, ibData{indices.data(), 0, 0};
        vb.Reset();
        ib.Reset();
        device->CreateBuffer(&vbDesc, &vbData, &vb);
        device->CreateBuffer(&ibDesc, &ibData, &ib);
    }
    const UINT stride = 8, offset = 0;
    ID3D10Buffer* buffer = vb.Get();
    device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    device->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    device->IASetInputLayout(pipeline.waterLayout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->DrawIndexed(indexCount, 0, 0);
}

/// <summary>Draws the water over the frame's colour, or a mask of where it draws.</summary>
std::vector<float> DrawWater(const Shot& setting, Frame& frame, bool mask, bool game = false)
{
    Target target = mask ? MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT) : frame.color;
    Target second = MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT);
    const float black[4]{};
    if (mask)
        device->ClearRenderTargetView(target.target.Get(), black);
    ID3D10RenderTargetView* targets[2]{target.target.Get(), second.target.Get()};
    device->OMSetRenderTargets(2, targets, frame.depthView.Get());
    device->OMSetDepthStencilState(pipeline.depthTest.Get(), 0);
    BindWater(frame, game);
    device->VSSetShader(game ? gameWater.vs.Get() : pipeline.waterVs.Get());
    device->PSSetShader(mask ? pipeline.maskPs.Get() : game ? gameWater.ps.Get() : pipeline.waterPs.Get());
    DrawWaterGrid(setting);
    device->OMSetRenderTargets(0, nullptr, nullptr);
    UnbindViews();
    return Read(target.texture.Get());
}

float Luma(const float* p)
{
    return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
}

/// <summary>Runs rest points through the water vertex shader and returns TEXCOORD3, 6 and 7 per point.</summary>
std::vector<float> WaterVertices(Frame& frame, const std::vector<float>& points, ID3DBlob* standard = nullptr)
{
    const D3D10_SO_DECLARATION_ENTRY outputs[]{{"TEXCOORD", standard ? 2u : 3u, 0, 4, 0}, {"TEXCOORD", 6, 0, 4, 0}, {"TEXCOORD", 7, 0, 4, 0}};
    auto* code = standard ? standard : pipeline.waterVsCode.Get();
    ComPtr<ID3D10VertexShader> tile;
    ComPtr<ID3D10InputLayout> layout;
    const D3D10_INPUT_ELEMENT_DESC xy{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
    if (standard && (FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), &tile)) ||
        FAILED(device->CreateInputLayout(&xy, 1, code->GetBufferPointer(), code->GetBufferSize(), &layout))))
        return {};
    ComPtr<ID3D10GeometryShader> streamOut;
    const UINT bytes = static_cast<UINT>(points.size() / 2 * 48);
    const D3D10_BUFFER_DESC soDesc{bytes, D3D10_USAGE_DEFAULT, D3D10_BIND_STREAM_OUTPUT, 0, 0};
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(points.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{points.data(), 0, 0};
    ComPtr<ID3D10Buffer> so, vb, staging;
    const D3D10_BUFFER_DESC stagingDesc{bytes, D3D10_USAGE_STAGING, 0, D3D10_CPU_ACCESS_READ, 0};
    if (FAILED(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(),
            code->GetBufferSize(), outputs, 3, 48, &streamOut)) ||
        FAILED(device->CreateBuffer(&soDesc, nullptr, &so)) || FAILED(device->CreateBuffer(&vbDesc, &vbData, &vb)) ||
        FAILED(device->CreateBuffer(&stagingDesc, nullptr, &staging)))
        return {};
    BindWater(frame);
    const UINT stride = 8, offset = 0;
    ID3D10Buffer* buffer = vb.Get();
    device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    device->IASetInputLayout(standard ? layout.Get() : pipeline.waterLayout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    device->VSSetShader(standard ? tile.Get() : pipeline.waterVs.Get());
    device->GSSetShader(streamOut.Get());
    device->PSSetShader(nullptr);
    ID3D10Buffer* target = so.Get();
    device->SOSetTargets(1, &target, &offset);
    device->Draw(static_cast<UINT>(points.size() / 2), 0);
    ID3D10Buffer* none{};
    device->SOSetTargets(1, &none, &offset);
    device->GSSetShader(nullptr);
    UnbindViews();
    device->CopyResource(staging.Get(), so.Get());
    std::vector<float> values(bytes / 4);
    void* data{};
    if (SUCCEEDED(staging->Map(D3D10_MAP_READ, 0, &data)))
    {
        std::memcpy(values.data(), data, bytes);
        staging->Unmap();
    }
    return values;
}

float Noise(float x, float z)
{
    return std::sin(x * 0.05f + std::sin(z * 0.031f) * 2.0f) * std::sin(z * 0.043f + 1.3f) * 0.5f +
        std::sin(x * 0.13f + z * 0.11f) * 0.25f;
}

const Float3 kSunColor{5.47f, 5.05f, 4.05f}, kSkyTop{0.25f, 0.45f, 0.85f}, kSkyHorizon{0.8f, 0.88f, 0.95f};

// Open sea with an island on the horizon, looking towards a low sun.
Shot Calm()
{
    return {"calm-sea", {0, 207, 0}, {0, -0.07f, 1}, 55, {0.15f, 0.22f, 1}, kSunColor, kSkyTop, kSkyHorizon, 4.0f, 0, 0, 0,
        100.0, [](float x, float z) {
            const float island = 140.0f * std::exp(-((x - 400) * (x - 400) + (z - 3200) * (z - 3200)) / (500.0f * 500.0f));
            return 150.0f + island + Noise(x, z) * 4.0f;
        }, 0, 2500, 3200};
}

Shot Storm()
{
    auto setting = Calm();
    setting.name = "storm-sea";
    setting.camera = {0, 214, 0};
    setting.wind = 18.0f;
    setting.rain = 0.7f;
    setting.sunColor = {1.6f, 1.6f, 1.7f};
    setting.skyTop = {0.32f, 0.35f, 0.4f};
    setting.skyHorizon = {0.45f, 0.48f, 0.52f};
    setting.sun = {0.4f, 0.5f, 1.0f};
    return setting;
}

// Signed distance seawards from a coastline running across the view at an angle.
float Seawards(float x, float z)
{
    return (120.0f + 0.35f * x - z) / std::sqrt(1.0f + 0.35f * 0.35f);
}

// Boulders under the shallows in front of the shore camera, for the refraction to show, and a sea stack standing out of
// the water behind them, for the reflections to show.
float Rocks(float x, float z)
{
    struct Rock
    {
        float x, z, radius, height;
    };
    static const Rock kRocks[] = {{-3.0f, 104.0f, 2.5f, 1.4f}, {2.0f, 97.0f, 3.0f, 2.2f}, {-9.0f, 92.0f, 2.2f, 2.0f},
        {6.0f, 86.0f, 3.5f, 2.6f}, {-1.0f, 78.0f, 2.8f, 2.4f}, {10.0f, 60.0f, 6.0f, 22.0f}};
    float height = 0.0f;
    for (const auto& rock : kRocks)
    {
        const float d2 = ((x - rock.x) * (x - rock.x) + (z - rock.z) * (z - rock.z)) / (rock.radius * rock.radius);
        height += rock.height * std::exp(-d2 * d2) * (1.0f + 0.15f * Noise(x * 3.0f, z * 3.0f));
    }
    return height;
}

// Beach shelving into the sea, from the sand looking out.
Shot Shore()
{
    return {"shoreline", {-10, 205.5f, 132}, {0.25f, -0.22f, -1}, 60, {0.6f, 0.5f, -0.3f}, kSunColor, kSkyTop, kSkyHorizon,
        7.0f, 0, 0, 0, 100.0, [](float x, float z) {
            const float s = Seawards(x, z);
            const float bed = std::max(200.0f - 0.12f * s - 0.0015f * s * s * (s > 0 ? 1.0f : 0.0f), 150.0f) + Noise(x, z) * 0.4f;
            return bed + Rocks(x, z);
        }, 0, 0, 1500};
}

// Looking down into the shallows over the boulders.
Shot Shallows()
{
    auto setting = Shore();
    setting.name = "shallows";
    setting.camera = {-2, 207, 120};
    setting.forward = {0.1f, -0.75f, -1};
    return setting;
}

// A river channel 40 m wide between grassy banks, running away from the camera.
Shot River()
{
    return {"river", {4, 211, 2530}, {0.0f, -0.22f, 1}, 60, {-0.5f, 0.6f, 0.4f}, kSunColor, kSkyTop, kSkyHorizon, 6.0f, 0,
        0, 0, 100.0, [](float x, float z) {
            const float wander = 12.0f * std::sin(z * 0.006f);
            const float across = std::fabs(x - wander);
            const float t = std::clamp((across - 14.0f) / 14.0f, 0.0f, 1.0f);
            return 196.5f + 10.0f * t * t * (3.0f - 2.0f * t) + Noise(x, z) * (0.3f + t);
        }, 0, 3000, 1200};
}

// The river between hills that rise 50 m either side, at dusk, from 13 m up on a bank like a player on foot.
Shot RiverDusk()
{
    auto setting = River();
    setting.name = "river-dusk";
    setting.camera = {-26, 213, 2480};
    setting.forward = {0.35f, -0.32f, 1};
    setting.sun = {0.5f, 0.06f, 1.0f};
    setting.sunColor = {1.6f, 0.8f, 0.35f};
    setting.skyTop = {0.12f, 0.15f, 0.3f};
    setting.skyHorizon = {0.55f, 0.38f, 0.3f};
    setting.wind = 4.5f;
    setting.height = [](float x, float z) {
        const float wander = 12.0f * std::sin(z * 0.006f);
        const float across = std::fabs(x - wander);
        const float t = std::clamp((across - 14.0f) / 14.0f, 0.0f, 1.0f);
        const float hill = std::clamp((across - 40.0f) / 80.0f, 0.0f, 1.0f);
        return 196.5f + 10.0f * t * t * (3.0f - 2.0f * t) + 45.0f * hill * hill * (3.0f - 2.0f * hill) +
            Noise(x, z) * (0.3f + t + 6.0f * hill);
    };
    return setting;
}

// The same river after sunset, from just above the water.
Shot RiverNight()
{
    auto setting = RiverDusk();
    setting.name = "river-night";
    setting.camera = {-14, 203.5f, 2500};
    setting.forward = {0.25f, -0.1f, 1};
    setting.sun = {0.5f, -0.15f, 1.0f};
    setting.sunColor = {0.02f, 0.025f, 0.05f};
    setting.skyTop = {0.02f, 0.025f, 0.06f};
    setting.skyHorizon = {0.07f, 0.075f, 0.12f};
    return setting;
}

// Centre line of the estuary's winding channel.
float EstuaryMiddle(float z)
{
    return 30.0f * std::sin(z * 0.004f);
}

// A sea-level estuary 150 m wide and 6 m deep between hills, at dusk, from 13 m up on its west bank like a player on
// foot.
Shot Estuary()
{
    auto setting = RiverDusk();
    setting.name = "estuary";
    setting.camera = {-95, 213, 2300};
    setting.forward = {0.55f, -0.22f, 1};
    setting.height = [](float x, float z) {
        const float across = std::fabs(x - EstuaryMiddle(z));
        const float bank = std::clamp((across - 60.0f) / 25.0f, 0.0f, 1.0f);
        const float hill = std::clamp((across - 110.0f) / 120.0f, 0.0f, 1.0f);
        return 194.0f + 10.0f * bank * bank * (3.0f - 2.0f * bank) + 55.0f * hill * hill * (3.0f - 2.0f * hill) +
            Noise(x, z) * (0.3f + bank + 6.0f * hill);
    };
    setting.centreX = 0;
    setting.centreZ = 2600;
    setting.extent = 1500;
    return setting;
}

// Close over the water in heavy rain.
Shot Rain()
{
    auto setting = Storm();
    setting.name = "rain-on-water";
    setting.camera = {0, 203, 0};
    setting.forward = {0, -0.45f, 1};
    setting.wind = 6.0f;
    setting.rain = 1.0f;
    return setting;
}

/// <summary>Offshore swell shrinks over the shallows while the incoming surf lifts the beach edge.</summary>
/// <remarks>Compares the RMS height over 24 s of the six shallowest and six deepest of 24 points 60 m away.</remarks>
int OffshoreTaller()
{
    // Look along the coast, so the ring runs from the shallows beside the beach out to deeper water.
    auto setting = Shore();
    setting.forward = {1.0f, -0.25f, -0.45f};
    constexpr int kPoints = 24, kGroup = 6;
    constexpr float kDistance = 60.0f;
    float squares[kPoints]{}, depth[kPoints]{}, surf[kPoints]{};
    int samples = 0;
    std::vector<float> points;
    for (int i = 0; i < kPoints; ++i)
    {
        const float angle = 0.45f + 1.4f * i / (kPoints - 1);
        points.insert(points.end(), {setting.camera.x + kDistance * std::sin(angle), setting.camera.z - kDistance * std::cos(angle)});
    }
    for (double time = 100.0; time < 124.0; time += 0.3, ++samples)
    {
        setting.time = time;
        auto frame = Prepare(setting);
        const auto out = WaterVertices(frame, points);
        if (out.size() < kPoints * 12)
            return 1;
        for (int i = 0; i < kPoints; ++i)
        {
            const float swell = out[i * 12 + 2], roller = out[i * 12 + 1] - swell;
            squares[i] += swell * swell;
            surf[i] += roller * roller;
            depth[i] = out[i * 12 + 7];
        }
    }
    std::vector<int> order(kPoints);
    for (int i = 0; i < kPoints; ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return depth[a] < depth[b]; });
    float shallow[2]{}, deep[2]{};
    float runup = 0, offshore = 0;
    for (int i = 0; i < kGroup; ++i)
    {
        shallow[0] += std::sqrt(squares[order[i]] / samples) / kGroup, shallow[1] += depth[order[i]] / kGroup;
        deep[0] += std::sqrt(squares[order[kPoints - 1 - i]] / samples) / kGroup, deep[1] += depth[order[kPoints - 1 - i]] / kGroup;
        runup += std::sqrt(surf[order[i]] / samples) / kGroup;
        offshore += std::sqrt(surf[order[kPoints - 1 - i]] / samples) / kGroup;
    }
    std::printf("  Waves %.0f m away: RMS height %.3f m over %.1f m of water, %.3f m over %.1f m.\n", kDistance, shallow[0],
        shallow[1], deep[0], deep[1]);
    std::printf("  Breaking surf RMS %.3f m on the beach, %.3f m offshore.\n", runup, offshore);
    return deep[1] > shallow[1] + 2.0f && deep[0] > 1.25f * shallow[0] && runup > 0.05f && offshore < 0.01f ? 0 : 1;
}

/// <summary>Near the camera, most water pixels touching the beach are foam: lace with gaps, never a dark line.</summary>
int FoamAtWaterline(const char* folder)
{
    const auto setting = Shore();
    auto frame = Prepare(setting);
    const auto linear = Read(frame.linear.texture.Get());
    const auto mask = DrawWater(setting, frame, true);
    const auto image = DrawWater(setting, frame, false);
    // A water pixel on the beach line is foam when it is at least as bright as the water 20 rows further out and close
    // to the brightness of the sand beside it: no dark gap between the foam and the beach.
    int edges = 0, foamy = 0;
    for (UINT y = 21; y + 1 < kHeight; ++y)
        for (UINT x = 1; x + 1 < kWidth; ++x)
        {
            const size_t i = static_cast<size_t>(y) * kWidth + x;
            if (mask[i * 4] < 0.5f || mask[(i - 20 * kWidth) * 4] < 0.5f)
                continue;
            size_t sand = 0;
            for (const size_t j : {i - 1, i + 1, i + kWidth})
                sand = mask[j * 4] < 0.5f && linear[j] < 150.0f ? j : sand;
            if (!sand)
                continue;
            ++edges;
            const float line = Luma(&image[i * 4]), open = Luma(&image[(i - 20 * kWidth) * 4]), beach = Luma(&image[sand * 4]);
            foamy += line >= open && line > beach * 0.85f;
        }
    std::printf("  %d of %d water pixels on the beach line are foam.\n", foamy, edges);
    if (folder)
        WriteImage(std::string(folder) + "/water-shoreline.bmp", image);
    return edges > 200 && foamy >= edges * 0.65 ? 0 : 1;
}

/// <summary>A shallow river holds most of the swell back; open sea keeps it.</summary>
int RiverCalm()
{
    auto setting = River();
    auto frame = Prepare(setting);
    std::vector<float> points{12.0f * std::sin(2640 * 0.006f), 2640.0f, 12.0f * std::sin(2700 * 0.006f), 2700.0f};
    const auto river = WaterVertices(frame, points);
    auto sea = Shore();
    auto seaFrame = Prepare(sea);
    const auto open = WaterVertices(seaFrame, {-30.0f, 30.0f});
    if (river.size() < 24 || open.size() < 12)
        return 1;
    bool calm = true;
    for (int i = 0; i < 2; ++i)
    {
        const float* r = &river[i * 12 + 4];
        std::printf("  River point %d: swell held back %.2f over %.1f m of water.\n", i, r[2], r[3]);
        calm &= r[2] > 0.5f;
    }
    std::printf("  Open sea: swell held back %.2f over %.1f m of water.\n", open[6], open[7]);
    return calm && open[6] < 0.3f ? 0 : 1;
}
void ShowcaseLog(const char* message)
{
    std::printf("  %s\n", message);
}

/// <summary>Walking along the estuary bank at one instant, the water at fixed world points keeps its height, depth
/// and swell share. Writes the frames drawn through the draw hook.</summary>
/// <remarks>Six camera positions 30 m apart at the same clock. Points sit across the channel 150 to 450 m ahead of
/// the first position; only points well inside the screen in every frame count, since the depth is read from the
/// screen.</remarks>
int EstuaryWalk(const char* folder)
{
    auto setting = Estuary();
    std::vector<float> points;
    for (float z = 2450.0f; z <= 2750.0f; z += 75.0f)
        for (float offset : {-55.0f, -25.0f, 0.0f, 25.0f, 55.0f})
            points.insert(points.end(), {EstuaryMiddle(z) + offset, z});
    const size_t count = points.size() / 2;
    std::vector<std::vector<float>> seen;
    std::vector<bool> inside(count, true);
    for (int step = 0; step < 6; ++step)
    {
        setting.camera.z = 2300.0f + 30.0f * step;
        setting.camera.x = EstuaryMiddle(setting.camera.z) - 95.0f;
        auto frame = Prepare(setting);
        seen.push_back(WaterVertices(frame, points));
        if (seen.back().size() < count * 12)
            return 1;
        for (size_t p = 0; p < count; ++p)
        {
            float clip[4];
            for (int i = 0; i < 4; ++i)
                clip[i] = points[p * 2] * frame.camera.rows[0][i] + kWater * frame.camera.rows[1][i] +
                    points[p * 2 + 1] * frame.camera.rows[2][i] + frame.camera.rows[3][i];
            inside[p] = inside[p] && clip[3] > 0.0f && std::fabs(clip[0] / clip[3]) < 0.75f && std::fabs(clip[1] / clip[3]) < 0.75f;
        }
        if (folder)
            WriteImage(std::string(folder) + "/water-estuary-walk-" + std::to_string(step) + ".bmp",
                DrawWater(setting, frame, false, true));
    }
    float height = 0, depth = 0, still = 0;
    int used = 0;
    for (size_t p = 0; p < count; ++p)
    {
        if (!inside[p])
            continue;
        ++used;
        for (size_t f = 1; f < seen.size(); ++f)
        {
            const float* a = &seen[0][p * 12];
            const float* b = &seen[f][p * 12];
            height = std::max(height, std::fabs(a[1] - b[1]));
            depth = std::max(depth, std::fabs(a[7] - b[7]));
            still = std::max(still, std::fabs(a[6] - b[6]));
        }
    }
    std::printf("  Estuary walk over %d points: the wave height moves %.3f m, the water depth %.2f m and the swell held "
        "back %.2f as the camera walks.\n", used, height, depth, still);
    return used >= 10 && height < 0.02f && depth < 1.5f && still < 0.15f ? 0 : 1;
}
/// <summary>Draws the scene filters over a rendered shot and returns the image.</summary>
/// <remarks>With keep, the filters' resources and their sky history carry over to the next call.</remarks>
// What another mod sends as the atmosphere, under the shot's own weather, and whether the game skipped its depth pass.
graphics::AtmosphereOverride sentWeather;
bool staleDepth{};
// The ground's wetness for the shot, or below zero for soaked in rain and dry otherwise.
float shotWetness = -1.0f;

std::vector<float> DrawScene(const Shot& setting, Frame& frame, const graphics::SceneFilters& chosen, bool keep = false)
{
    const auto& lens = frame.camera;
    graphics::View view;
    const Float3 axes[3]{lens.right, lens.up, lens.forward * -1.0f};
    for (int i = 0; i < 3; ++i)
    {
        view.right[i] = (&axes[0].x)[i];
        view.up[i] = (&axes[1].x)[i];
        view.back[i] = (&axes[2].x)[i];
    }
    view.origin[0] = setting.camera.x, view.origin[1] = setting.camera.y, view.origin[2] = setting.camera.z;
    constexpr float kFar = 50000.0f;
    view.projection[0] = 1.0f / lens.tanX;
    view.projection[5] = 1.0f / lens.tanY;
    view.projection[10] = kFar / (kNear - kFar);
    view.projection[11] = -1.0f;
    view.projection[14] = kNear * kFar / (kNear - kFar);
    const auto sun = Normalize(setting.sun);
    view.sun[0] = sun.x, view.sun[1] = sun.y, view.sun[2] = sun.z;
    view.sunColor[0] = setting.sunColor.x / 5.5f, view.sunColor[1] = setting.sunColor.y / 5.5f,
    view.sunColor[2] = setting.sunColor.z / 5.5f;
    view.hasSun = true;
    view.depth = frame.linear.view.Get();
    view.depthCurrent = !staleDepth;
    if (staleDepth)
        view.submergedDepth = graphics::SubmergedDepth();
    const float total = setting.rain + setting.snow + setting.dust;
    view.precipitation = total;
    graphics::AtmosphereOverride weather = sentWeather;
    weather.precipitation = total;
    weather.snowShare = total > 0.0f ? setting.snow / total : 0.0f;
    weather.dustShare = total > 0.0f ? setting.dust / total : 0.0f;
    weather.windSpeed = setting.wind;
    // The clouds the game's weather would show: broken when dry, overcast in heavy rain.
    if (weather.cloudCoverage < 0.0f)
        weather.cloudCoverage = 0.6f + 0.35f * setting.rain;
    graphics::SetAtmosphereOverride(&weather, true);
    using namespace graphics::scene;
    if (shotWetness >= 0.0f)
        snapWetness = false;
    if (!keep || !resources)
    {
        delete resources;
        resources = nullptr;
    }
    graphics::scene::log = &ShowcaseLog;
    filters = chosen;
    precipitationState = {};
    // Rain has been falling long enough to soak the ground.
    precipitationState.wetness = shotWetness >= 0.0f ? shotWetness : setting.rain > 0.0f ? 1.0f : 0.0f;
    const bool drawn = Draw(device.Get(), frame.color.texture.Get(), &view);
    graphics::SetAtmosphereOverride(nullptr, true);
    if (!keep)
    {
        delete resources;
        resources = nullptr;
    }
    return drawn ? Read(frame.color.texture.Get()) : std::vector<float>{};
}

/// <summary>Draws the enhanced precipitation over a rendered shot and returns the image.</summary>
std::vector<float> DrawPrecipitation(const Shot& setting, Frame& frame)
{
    graphics::SceneFilters chosen{};
    chosen.precipitation = 1;
    return DrawScene(setting, frame, chosen);
}

/// <summary>Rain, snow and dust each change a visible share of the picture without covering it.</summary>
int RenderPrecipitation(const Shot& setting, const char* folder)
{
    auto frame = Prepare(setting);
    const auto before = DrawWater(setting, frame, false);
    const auto after = DrawPrecipitation(setting, frame);
    if (before.empty() || after.size() != before.size())
        return 1;
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); i += 4)
        changed += std::fabs(Luma(&after[i]) - Luma(&before[i])) > 0.03f * Luma(&before[i]) + 0.001f;
    const float share = static_cast<float>(changed) / (before.size() / 4);
    std::printf("  %s: precipitation changes %.1f%% of the pixels.\n", setting.name, share * 100.0f);
    if (folder)
        WriteImage(std::string(folder) + "/precipitation-" + setting.name + ".bmp", after);
    return share > 0.005f && share < 0.9f ? 0 : 1;
}

Shot RainOnBeach()
{
    auto setting = Shore();
    setting.name = "rain";
    setting.rain = 1.0f;
    setting.wind = 8.0f;
    setting.sunColor = {1.2f, 1.2f, 1.3f};
    setting.skyTop = {0.3f, 0.33f, 0.38f};
    setting.skyHorizon = {0.45f, 0.48f, 0.52f};
    return setting;
}

/// <summary>A 15 m/s crosswind carries rain 9 m sideways for every 9 m fallen at every distance.</summary>
int RainDirection(const char* folder)
{
    auto setting = RainOnBeach();
    setting.forward = {0, 0, 1};
    setting.wind = 15.0f;
    auto frame = Prepare(setting);
    const float sky[]{0.1f, 0.1f, 0.1f, 1.0f}, farDepth[]{50000.0f, 0, 0, 0};
    device->ClearRenderTargetView(frame.color.target.Get(), sky);
    device->ClearRenderTargetView(frame.linear.target.Get(), farDepth);
    sentWeather.windDirection[0] = 1.0f;
    sentWeather.windDirection[1] = 0.0f;
    shotWetness = 0.0f;
    const auto image = DrawPrecipitation(setting, frame);
    sentWeather = {};
    shotWetness = -1.0f;
    if (image.empty())
        return 1;
    if (folder)
        WriteImage(std::string(folder) + "/rain-crosswind.bmp", image);
    double along = 0, across = 0;
    for (UINT y = 0; y + 1 < kHeight; ++y)
        for (UINT x = 1; x + 1 < kWidth; ++x)
        {
            const auto* p = &image[(y * kWidth + x) * 4];
            const auto a = Luma(p) - Luma(p + (kWidth + 1) * 4);
            const auto b = Luma(p) - Luma(p + (kWidth - 1) * 4);
            along += a * a;
            across += b * b;
        }
    std::printf("  Crosswind rain: variation along streaks %.3f, across %.3f.\n", along, across);
    return across > 0 && along < 0.35 * across ? 0 : 1;
}

Shot RainAtNight()
{
    auto setting = RainOnBeach();
    setting.name = "rain-night";
    setting.sun = {0.3f, -0.4f, 0.2f};
    setting.sunColor = {0.02f, 0.025f, 0.04f};
    setting.skyTop = {0.008f, 0.01f, 0.018f};
    setting.skyHorizon = {0.015f, 0.02f, 0.03f};
    return setting;
}

/// <summary>Precipitation at one instant sits on the same world points as the camera turns: the precipitation seen
/// before a 7 degree turn, carried to the turned camera's pixels, matches the turned frame's.</summary>
/// <remarks>Compares the correlation of the carried change with the turned frame's against that of the unmoved one.
/// Writes both frames.</remarks>
int Turn(Shot setting, const char* folder)
{
    graphics::SetCloudClock(37.0f);
    setting.forward = {0.25f, -0.35f, -1};
    std::vector<float> change[2];
    Lens lens[2];
    for (int k = 0; k < 2; ++k)
    {
        if (k)
        {
            const float a = 0.12f;
            const Float3 f = setting.forward;
            setting.forward = {f.x * std::cos(a) - f.z * std::sin(a), f.y, f.x * std::sin(a) + f.z * std::cos(a)};
        }
        auto frame = Prepare(setting);
        lens[k] = frame.camera;
        const auto before = DrawWater(setting, frame, false);
        const auto after = DrawPrecipitation(setting, frame);
        if (before.empty() || after.size() != before.size())
            return 1;
        if (folder)
            WriteImage(std::string(folder) + "/precipitation-turn-" + setting.name + "-" + std::to_string(k) + ".bmp", after);
        change[k].resize(before.size() / 4);
        for (size_t i = 0; i < change[k].size(); ++i)
            change[k][i] = Luma(&after[i * 4]) - Luma(&before[i * 4]);
    }
    graphics::SetCloudClock(-1.0f);
    // Only the fine detail counts, drops and splashes: the soaked ground's broad darkening matches either way.
    for (auto& image : change)
    {
        std::vector<float> fine(image.size());
        for (UINT y = 3; y + 3 < kHeight; ++y)
            for (UINT x = 3; x + 3 < kWidth; ++x)
            {
                float sum = 0;
                for (int dy = -3; dy <= 3; ++dy)
                    for (int dx = -3; dx <= 3; ++dx)
                        sum += image[(y + dy) * kWidth + x + dx];
                fine[static_cast<size_t>(y) * kWidth + x] = image[static_cast<size_t>(y) * kWidth + x] - sum / 49.0f;
            }
        image = std::move(fine);
    }
    double carried[3]{}, unmoved[3]{};
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x)
        {
            const float nx = (x + 0.5f) / kWidth * 2.0f - 1.0f, ny = 1.0f - (y + 0.5f) / kHeight * 2.0f;
            const Float3 ray = lens[1].right * (nx * lens[1].tanX) + lens[1].up * (ny * lens[1].tanY) + lens[1].forward;
            const float ahead = Dot(ray, lens[0].forward);
            const float px = (Dot(ray, lens[0].right) / (ahead * lens[0].tanX) * 0.5f + 0.5f) * kWidth;
            const float py = (0.5f - Dot(ray, lens[0].up) / (ahead * lens[0].tanY) * 0.5f) * kHeight;
            if (px < 0 || py < 0 || px >= kWidth || py >= kHeight)
                continue;
            const float now = change[1][static_cast<size_t>(y) * kWidth + x];
            const float from = change[0][static_cast<size_t>(py) * kWidth + static_cast<size_t>(px)];
            const float same = change[0][static_cast<size_t>(y) * kWidth + x];
            carried[0] += now * from, carried[1] += from * from, carried[2] += now * now;
            unmoved[0] += now * same, unmoved[1] += same * same, unmoved[2] += now * now;
        }
    const double a = carried[0] / std::sqrt(carried[1] * carried[2] + 1e-12), b = unmoved[0] / std::sqrt(unmoved[1] * unmoved[2] + 1e-12);
    std::printf("  %s over a camera turn: carried with the world it correlates %.2f, left on the screen %.2f.\n",
        setting.name, a, b);
    return a > 0.5 && a > b + 0.2 ? 0 : 1;
}

Shot SnowOnHills()
{
    auto setting = River();
    setting.name = "snow";
    setting.snow = 0.8f;
    setting.wind = 4.0f;
    setting.sunColor = {2.0f, 2.0f, 2.1f};
    setting.skyTop = {0.5f, 0.55f, 0.6f};
    setting.skyHorizon = {0.7f, 0.72f, 0.75f};
    return setting;
}

Shot Sandstorm()
{
    auto setting = Shore();
    setting.name = "sandstorm";
    setting.dust = 1.0f;
    setting.wind = 14.0f;
    setting.skyTop = {0.55f, 0.5f, 0.42f};
    setting.skyHorizon = {0.75f, 0.66f, 0.52f};
    return setting;
}

// Rolling green hills from 900 m up at noon, under the cloud base.
Shot JungleNoon()
{
    return {"jungle-noon", {0, 1100, 0}, {0.0f, -0.45f, 1}, 60, {0.3f, 1.0f, 0.4f}, kSunColor, kSkyTop, kSkyHorizon, 4.0f, 0,
        0, 0, 100.0, [](float x, float z) {
            return 235.0f + 45.0f * std::sin(x * 0.004f) * std::cos(z * 0.003f) + 20.0f * std::sin((x + z) * 0.009f) +
                Noise(x, z) * 3.0f;
        }, 0, 3000, 6000};
}

Shot Dusk()
{
    auto setting = JungleNoon();
    setting.name = "dusk";
    setting.sun = {0.5f, 0.09f, 1.0f};
    setting.sunColor = {2.6f, 1.4f, 0.6f};
    setting.skyTop = {0.3f, 0.36f, 0.55f};
    setting.skyHorizon = {0.95f, 0.62f, 0.38f};
    return setting;
}

Shot StormHills()
{
    auto setting = JungleNoon();
    setting.name = "storm";
    setting.rain = 1.0f;
    setting.wind = 14.0f;
    setting.sunColor = {1.4f, 1.4f, 1.5f};
    setting.skyTop = {0.3f, 0.33f, 0.38f};
    setting.skyHorizon = {0.45f, 0.48f, 0.52f};
    return setting;
}

Shot Desert()
{
    auto setting = JungleNoon();
    setting.name = "desert";
    setting.desert = true;
    return setting;
}

Shot DesertSandstorm()
{
    auto setting = Desert();
    setting.name = "desert-sandstorm";
    setting.dust = 1.0f;
    setting.wind = 14.0f;
    setting.sunColor = {3.0f, 2.6f, 2.0f};
    setting.skyTop = {0.55f, 0.5f, 0.42f};
    setting.skyHorizon = {0.75f, 0.66f, 0.52f};
    return setting;
}

/// <summary>Cloud shadows, sky ambient and the weather grade together change the picture drawn with fog, clouds and
/// precipitation. Writes the images before and after side by side.</summary>
int RenderLook(const Shot& setting, const char* folder)
{
    graphics::SceneFilters chosen{};
    chosen.fog = 2;
    chosen.clouds = 2;
    chosen.precipitation = 1;
    graphics::SetCloudClock(900.0f);
    auto plain = Prepare(setting);
    DrawWater(setting, plain, false);
    const auto before = DrawScene(setting, plain, chosen);
    chosen.cloudShadows = chosen.skyAmbient = chosen.weatherGrade = true;
    auto looked = Prepare(setting);
    DrawWater(setting, looked, false);
    const auto after = DrawScene(setting, looked, chosen);
    graphics::SetCloudClock(-1.0f);
    if (before.empty() || after.size() != before.size())
        return 1;
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); i += 4)
        changed += std::fabs(Luma(&after[i]) - Luma(&before[i])) > 0.01f ||
            std::fabs((after[i] - after[i + 2]) - (before[i] - before[i + 2])) > 0.01f;
    const float share = static_cast<float>(changed) / (before.size() / 4);
    std::printf("  %s: cloud shadows, sky ambient and grade change %.1f%% of the pixels.\n", setting.name, share * 100.0f);
    if (folder)
    {
        std::vector<float> both(before.size() * 2);
        for (UINT y = 0; y < kHeight; ++y)
        {
            std::copy_n(&before[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8]);
            std::copy_n(&after[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8 + kWidth * 4]);
        }
        WriteImage(std::string(folder) + "/look-" + setting.name + ".bmp", both, kWidth * 2);
    }
    return share > 0.05f ? 0 : 1;
}

/// <summary>The scene filters at their recommended levels keep the brightness of the game's own picture.</summary>
/// <remarks>Compares the mean linear light of the land, with the image squared out of its gamma 2, against the picture
/// with no filters, which must stay above 80% of it. Writes the two side by side.</remarks>
int RenderBrightness(const Shot& setting, const char* folder)
{
    graphics::SetCloudClock(900.0f);
    auto plain = Prepare(setting);
    DrawWater(setting, plain, false);
    const auto stock = Read(plain.color.texture.Get());
    graphics::SceneFilters chosen{};
    chosen.fog = 2;
    chosen.clouds = 3;
    chosen.sunShafts = 3;
    chosen.bounce = 1;
    chosen.cloudShadows = chosen.skyAmbient = chosen.weatherGrade = true;
    auto filtered = Prepare(setting);
    DrawWater(setting, filtered, false);
    const auto after = DrawScene(setting, filtered, chosen);
    graphics::SetCloudClock(-1.0f);
    if (after.size() != stock.size())
        return 1;
    const auto depth = Read(plain.linear.texture.Get());
    double before = 0, now = 0;
    for (size_t i = 0; i < depth.size(); ++i)
    {
        if (depth[i] > 40000.0f)
            continue;
        const float a = Luma(&stock[i * 4]), b = Luma(&after[i * 4]);
        before += a * a, now += b * b;
    }
    const double ratio = before > 0 ? now / before : 0;
    std::printf("  %s: the filters keep %.0f%% of the land's light.\n", setting.name, ratio * 100.0);
    if (folder)
    {
        std::vector<float> both(stock.size() * 2);
        for (UINT y = 0; y < kHeight; ++y)
        {
            std::copy_n(&stock[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8]);
            std::copy_n(&after[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8 + kWidth * 4]);
        }
        WriteImage(std::string(folder) + "/brightness-" + setting.name + ".bmp", both, kWidth * 2);
    }
    return ratio > 0.8 ? 0 : 1;
}

/// <summary>Brightness 150% gives the land half as much light again, and gamma 1.2 lifts it without moving black or
/// white.</summary>
int RenderLevels(const char* folder)
{
    const auto setting = JungleNoon();
    graphics::SceneFilters chosen{};
    chosen.levels = true;
    const auto draw = [&](float brightness, float gamma) {
        graphics::SetLevels(brightness, gamma);
        auto frame = Prepare(setting);
        DrawWater(setting, frame, false);
        auto image = DrawScene(setting, frame, chosen);
        graphics::SetLevels(1.0f, 1.0f);
        return image;
    };
    const auto plain = draw(1.0f, 1.0f), brighter = draw(1.5f, 1.0f), lifted = draw(1.0f, 1.2f);
    if (plain.empty() || brighter.size() != plain.size() || lifted.size() != plain.size())
        return 1;
    double light[3]{};
    for (size_t i = 0; i < plain.size(); i += 4)
    {
        const float a = Luma(&plain[i]), b = Luma(&brighter[i]), c = Luma(&lifted[i]);
        light[0] += a * a, light[1] += b * b, light[2] += c * c;
    }
    const double ratio = light[1] / light[0], lift = light[2] / light[0];
    std::printf("  Brightness 150%% gives %.0f%% of the light, gamma 1.2 gives %.0f%%.\n", ratio * 100.0, lift * 100.0);
    if (folder)
        WriteImage(std::string(folder) + "/levels-brighter.bmp", brighter);
    return ratio > 1.35 && ratio < 1.55 && lift > 1.05 ? 0 : 1;
}

/// <summary>Clear midday from 10 m above a headland 80 m high: sea out to islands 6 and 11 km away.</summary>
Shot ClearCoast()
{
    return {"clear-coast", {0, 240, 0}, {0.1f, -0.05f, 1}, 60, {0.3f, 1.0f, 0.5f}, kSunColor, kSkyTop, kSkyHorizon, 5.0f, 0,
        0, 0, 100.0, [](float x, float z) {
            const auto island = [&](float cx, float cz, float r, float h) {
                return h * std::exp(-((x - cx) * (x - cx) + (z - cz) * (z - cz)) / (r * r));
            };
            const float headland = 80.0f * std::exp(-(x * x + z * z) / (300.0f * 300.0f));
            return 150.0f + headland + island(-1500, 6000, 900, 420) + island(2500, 11000, 1600, 700) + Noise(x, z) * 4.0f;
        }, 0, 5500, 6500};
}

/// <summary>A city waterfront: from a quay 8 m above the sea, looking out to an island 8 km away.</summary>
Shot Waterfront()
{
    auto setting = ClearCoast();
    setting.name = "waterfront";
    setting.camera = {300, 208, 250};
    setting.forward = {-0.15f, -0.02f, 1};
    setting.height = [](float x, float z) {
        const float quay = z < 300.0f ? 205.0f : 150.0f;
        return quay + 600.0f * std::exp(-((x - 1000) * (x - 1000) + (z - 8000) * (z - 8000)) / (1400.0f * 1400.0f)) +
            Noise(x, z) * 2.0f;
    };
    return setting;
}

/// <summary>Overcast haze corrects a blue ridge without recolouring a blue object near the camera.</summary>
int RenderOvercastDistance()
{
    auto setting = ClearCoast();
    setting.forward = {0, 0, 1};
    auto frame = Prepare(setting);
    const float blue[]{0.07f, 0.25f, 0.48f, 1.0f};
    device->ClearRenderTargetView(frame.color.target.Get(), blue);
    std::vector<float> depth(kWidth * kHeight, 1800.0f);
    for (UINT y = 0; y < kHeight; ++y)
        std::fill_n(depth.begin() + y * kWidth, kWidth / 2, 5.0f);
    device->UpdateSubresource(frame.linear.texture.Get(), 0, nullptr, depth.data(), kWidth * sizeof(float), 0);
    sentWeather = {};
    sentWeather.cloudCoverage = 0.8f;
    sentWeather.fogDensity = 2.2f;
    sentWeather.fogColor[0] = 0.52f, sentWeather.fogColor[1] = 0.55f, sentWeather.fogColor[2] = 0.58f;
    sentWeather.fogColorWeight = 0.45f;
    graphics::SceneFilters chosen{};
    chosen.fog = 3;
    const auto picture = DrawScene(setting, frame, chosen);
    sentWeather = {};
    if (picture.empty())
        return 1;
    const auto cast = [&](UINT x) {
        const auto i = (kHeight / 2 * kWidth + x) * 4;
        return picture[i + 2] - picture[i];
    };
    const float closeBlue = cast(kWidth / 2 - 10), farBlue = cast(kWidth / 2 + 10);
    std::printf("  Overcast blue minus red: nearby %.3f, ridge %.3f.\n", closeBlue, farBlue);
    return closeBlue > 0.39f && farBlue > 0.0f && farBlue < 0.17f ? 0 : 1;
}

/// <summary>Height Fog Medium on a clear day keeps the far land and sea in colour: the chroma of the band around the
/// horizon keeps at least 70% of what it has with no fog. Writes the two side by side.</summary>
int RenderClearDistance(const Shot& setting, const char* folder)
{
    const auto draw = [&](int fog) {
        graphics::SceneFilters chosen{};
        chosen.fog = fog;
        auto frame = Prepare(setting);
        DrawWater(setting, frame, false);
        return DrawScene(setting, frame, chosen);
    };
    const auto clear = draw(0), fogged = draw(2);
    if (clear.empty() || fogged.size() != clear.size())
        return 1;
    // The band from 60 rows above the centre to 30 below, around the horizon line.
    const auto chroma = [](const float* p) { return std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]}); };
    double lead[2]{};
    for (UINT y = kHeight / 2 - 60; y < kHeight / 2 + 30; ++y)
        for (UINT x = 0; x < kWidth; ++x)
        {
            const size_t i = (static_cast<size_t>(y) * kWidth + x) * 4;
            lead[0] += chroma(&clear[i]);
            lead[1] += chroma(&fogged[i]);
        }
    const double kept = lead[0] > 0 ? lead[1] / lead[0] : 0;
    std::printf("  %s: Height Fog Medium keeps %.0f%% of the colour at the horizon.\n", setting.name, kept * 100.0);
    if (folder)
    {
        std::vector<float> both(clear.size() * 2);
        for (UINT y = 0; y < kHeight; ++y)
        {
            std::copy_n(&clear[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8]);
            std::copy_n(&fogged[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8 + kWidth * 4]);
        }
        WriteImage(std::string(folder) + "/clear-" + setting.name + ".bmp", both, kWidth * 2);
    }
    return kept > 0.7 ? 0 : 1;
}

/// <summary>Mean absolute luma difference between two images.</summary>
double LumaDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    double sum = 0;
    for (size_t i = 0; i < a.size(); i += 4)
        sum += std::fabs(Luma(&a[i]) - Luma(&b[i]));
    return sum / (a.size() / 4);
}

/// <summary>TAA reprojects the history with the camera: held still it returns the frame unchanged, and turning 0.5
/// degrees a frame for 8 frames it stays within 0.03 of the plain final frame, with no smear. A frame 6% brighter than
/// the one before keeps over a third of the history's difference, so the history is used. Writes the plain and TAA final
/// frames side by side.</summary>
int RenderTemporal(const char* folder)
{
    auto setting = JungleNoon();
    const auto frameAt = [&](int step, int antiAliasing, bool keep) {
        const float yaw = 0.0087f * step;
        setting.forward = {std::sin(yaw), -0.45f, std::cos(yaw)};
        graphics::SceneFilters chosen{};
        chosen.antiAliasing = antiAliasing;
        // The plain frame takes the light sharpening TAA adds.
        chosen.sharpening = 0.35f;
        auto frame = Prepare(setting);
        DrawWater(setting, frame, false);
        return DrawScene(setting, frame, chosen, keep);
    };
    std::vector<float> still;
    for (int i = 0; i < 6; ++i)
        still = frameAt(0, 4, true);
    // A frame drawn without keep starts the filters afresh, ending the TAA history.
    const auto plainStill = frameAt(0, 0, false);
    std::vector<float> turned;
    for (int i = 0; i < 8; ++i)
        turned = frameAt(i, 4, true);
    const auto plainTurned = frameAt(7, 0, false);
    if (still.size() != plainStill.size() || turned.size() != plainTurned.size() || still.empty())
        return 1;
    const double held = LumaDifference(still, plainStill), turning = LumaDifference(turned, plainTurned);
    std::printf("  TAA differs from the plain frame by %.4f held still and %.4f turning.\n", held, turning);
    const auto plainDim = frameAt(7, 0, false);
    setting.sunColor = setting.sunColor * 1.06f;
    const auto plainBright = frameAt(7, 0, false);
    setting.sunColor = setting.sunColor * (1.0f / 1.06f);
    frameAt(7, 4, true);
    setting.sunColor = setting.sunColor * 1.06f;
    const auto blended = frameAt(7, 4, true);
    const double change = LumaDifference(plainDim, plainBright), kept = LumaDifference(blended, plainBright);
    std::printf("  TAA keeps %.0f%% of a 6%% brightening's difference from the history.\n", change > 0 ? kept / change * 100.0 : 0.0);
    if (folder)
    {
        std::vector<float> both(turned.size() * 2);
        for (UINT y = 0; y < kHeight; ++y)
        {
            std::copy_n(&plainTurned[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8]);
            std::copy_n(&turned[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8 + kWidth * 4]);
        }
        WriteImage(std::string(folder) + "/temporal-turn.bmp", both, kWidth * 2);
    }
    return held < 0.01 && turning < 0.03 && kept > change / 3 && kept <= change ? 0 : 1;
}

/// <summary>Counts hard luma steps between neighbouring pixels, the stair steps anti-aliasing smooths.</summary>
size_t HardSteps(const std::vector<float>& image)
{
    size_t steps = 0;
    for (UINT y = 0; y + 1 < kHeight; ++y)
        for (UINT x = 0; x + 1 < kWidth; ++x)
        {
            const size_t i = (static_cast<size_t>(y) * kWidth + x) * 4;
            const float here = Luma(&image[i]);
            steps += std::fabs(here - Luma(&image[i + 4])) > 0.25f;
            steps += std::fabs(here - Luma(&image[i + kWidth * 4])) > 0.25f;
        }
    return steps;
}

/// <summary>FXAA High and SMAA both smooth the hill and sky edges of a jungle noon: each leaves fewer hard steps than
/// no anti-aliasing. Writes the three side by side, at twice the size around the horizon.</summary>
int RenderAntiAliasing(const char* folder)
{
    const auto setting = JungleNoon();
    const auto draw = [&](int antiAliasing) {
        graphics::SceneFilters chosen{};
        chosen.antiAliasing = antiAliasing;
        auto frame = Prepare(setting);
        DrawWater(setting, frame, false);
        return DrawScene(setting, frame, chosen);
    };
    const std::vector<float> images[3]{draw(0), draw(2), draw(3)};
    for (const auto& image : images)
        if (image.size() != static_cast<size_t>(kWidth) * kHeight * 4)
            return 1;
    const size_t off = HardSteps(images[0]), fxaa = HardSteps(images[1]), smaa = HardSteps(images[2]);
    std::printf("  Hard steps: %zu with no anti-aliasing, %zu with FXAA High, %zu with SMAA.\n", off, fxaa, smaa);
    if (folder)
    {
        // Each panel a third of the width: the centre of the frame, doubled.
        constexpr UINT panel = kWidth / 3;
        std::vector<float> zoomed(static_cast<size_t>(kWidth) * kHeight * 4);
        for (int k = 0; k < 3; ++k)
            for (UINT y = 0; y < kHeight; ++y)
                for (UINT x = 0; x < panel; ++x)
                {
                    const UINT sx = kWidth / 2 - panel / 4 + x / 2, sy = kHeight / 4 + y / 2;
                    std::copy_n(&images[k][(static_cast<size_t>(sy) * kWidth + sx) * 4], 4,
                        &zoomed[(static_cast<size_t>(y) * kWidth + k * panel + x) * 4]);
                }
        WriteImage(std::string(folder) + "/anti-aliasing.bmp", zoomed);
    }
    return fxaa < off && smaa < off ? 0 : 1;
}

/// <summary>A lightning flash in the game's sky reaches the fog and clouds on the same frame: the storm is drawn
/// once, then again with the sky and light three times brighter, keeping the sky history between.</summary>
int RenderFlash(const char* folder)
{
    graphics::SceneFilters chosen{};
    chosen.fog = 3;
    chosen.clouds = 2;
    graphics::SetCloudClock(900.0f);
    auto setting = StormHills();
    auto steady = Prepare(setting);
    DrawWater(setting, steady, false);
    const auto before = DrawScene(setting, steady, chosen, true);
    auto flash = setting;
    flash.skyTop = setting.skyTop * 3.0f;
    flash.skyHorizon = setting.skyHorizon * 3.0f;
    auto lit = Prepare(flash);
    const auto raw = DrawWater(flash, lit, false);
    const auto after = DrawScene(flash, lit, chosen, true);
    using namespace graphics::scene;
    delete resources;
    resources = nullptr;
    graphics::SetCloudClock(-1.0f);
    if (before.empty() || after.size() != before.size() || raw.size() != before.size())
        return 1;
    // The far land just below the horizon, where the fog covers most of the picture.
    double hazeBefore = 0, hazeAfter = 0, plain = 0;
    for (UINT y = 175; y < 200; ++y)
        for (UINT x = 0; x < kWidth; ++x)
        {
            const size_t i = (static_cast<size_t>(y) * kWidth + x) * 4;
            hazeBefore += Luma(&before[i]);
            hazeAfter += Luma(&after[i]);
            plain += Luma(&raw[i]);
        }
    std::printf("  Lightning flash: far haze brightens %.2fx (land under it %.2fx brighter before the fog).\n",
        hazeAfter / std::max(hazeBefore, 1e-6), plain / std::max(hazeBefore, 1e-6));
    if (folder)
    {
        std::vector<float> both(before.size() * 2);
        for (UINT y = 0; y < kHeight; ++y)
        {
            std::copy_n(&before[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8]);
            std::copy_n(&after[y * kWidth * 4], kWidth * 4, &both[y * kWidth * 8 + kWidth * 4]);
        }
        WriteImage(std::string(folder) + "/flash.bmp", both, kWidth * 2);
    }
    return hazeAfter > hazeBefore * 1.5 ? 0 : 1;
}

/// <summary>Draws a shot through the shader swaps' draw hook, as the game does, and checks the water for blocks of
/// colour and for foam brighter than the scene's light.</summary>
/// <remarks>A block is a water pixel whose brightness steps by more than a third against both the pixel two to the
/// side and the pixel two below it. The brightest water, short of the sun's glint in the top half percent, may not
/// outshine the brightest land or sky by half again. Under 1% of the water may show the land unchanged, which is
/// where the water failed to draw.</remarks>
int RenderGameWater(const Shot& setting, const char* folder)
{
    // The hook's sea moves with the clock, so the mask gets a frame of its own rather than the image's depth.
    auto frame = Prepare(setting);
    const auto land = Read(frame.color.texture.Get());
    const auto image = DrawWater(setting, frame, false, true);
    auto masked = Prepare(setting);
    const auto mask = DrawWater(setting, masked, true, true);
    if (image.empty() || mask.empty())
        return 1;
    if (folder)
        WriteImage(std::string(folder) + "/water-" + setting.name + "-game.bmp", image);
    float brightestLand = 0.0f;
    std::vector<float> lumas;
    int water = 0, steps = 0, undrawn = 0;
    for (UINT y = 0; y + 2 < kHeight; ++y)
        for (UINT x = 0; x + 2 < kWidth; ++x)
        {
            const size_t i = static_cast<size_t>(y) * kWidth + x;
            if (mask[i * 4] < 0.5f)
            {
                brightestLand = std::max(brightestLand, Luma(&land[i * 4]));
                continue;
            }
            lumas.push_back(Luma(&image[i * 4]));
            undrawn += std::fabs(image[i * 4] - land[i * 4]) + std::fabs(image[i * 4 + 1] - land[i * 4 + 1]) +
                std::fabs(image[i * 4 + 2] - land[i * 4 + 2]) < 1e-5f;
            const size_t right = i + 2, down = i + 2 * kWidth;
            if (mask[right * 4] < 0.5f || mask[down * 4] < 0.5f)
                continue;
            ++water;
            const float here = Luma(&image[i * 4]);
            const float side = std::fabs(Luma(&image[right * 4]) - here), below = std::fabs(Luma(&image[down * 4]) - here);
            steps += side > here * 0.33f && below > here * 0.33f;
        }
    std::sort(lumas.begin(), lumas.end());
    const float brightestWater = lumas.empty() ? 0.0f : lumas[lumas.size() * 995 / 1000];
    std::printf("  %s through the draw hook: %d of %d water pixels step sharply, %d show the land undrawn; brightest "
        "water %.3f, land %.3f.\n", setting.name, steps, water, undrawn, brightestWater, brightestLand);
    return water > 1000 && steps < water / 40 && undrawn < static_cast<int>(lumas.size() / 100) && brightestWater < std::max(brightestLand * 1.5f, 0.05f) ? 0 : 1;
}

int RenderWater(const Shot& setting, const char* folder)
{
    auto frame = Prepare(setting);
    const auto image = DrawWater(setting, frame, false);
    if (image.empty())
        return 1;
    if (folder)
        WriteImage(std::string(folder) + "/water-" + setting.name + ".bmp", image);
    return 0;
}

// The world water map baked from the installed game.
graphics::watermap::Map panau;

// Terrain height of the baked map, filtered between texels.
float PanauHeight(float x, float z)
{
    using namespace graphics::watermap;
    const float u = std::clamp((x - kOrigin) / kTexel - 0.5f, 0.0f, kSize - 1.001f);
    const float v = std::clamp((z - kOrigin) / kTexel - 0.5f, 0.0f, kSize - 1.001f);
    const int i = static_cast<int>(u), j = static_cast<int>(v);
    const float a = u - i, b = v - j;
    const auto at = [](int x, int y) { return panau.texels[(static_cast<size_t>(y) * kSize + x) * 4]; };
    return (at(i, j) * (1 - a) + at(i + 1, j) * a) * (1 - b) + (at(i, j + 1) * (1 - a) + at(i + 1, j + 1) * a) * b;
}

/// <summary>A camera standing back from the water point on its nearest land, up metres above the ground.</summary>
Float3 OnShore(float x, float z, float back, float up)
{
    float landX = x, landZ = z, nearest = 1e12f;
    for (float dz = -1500; dz <= 1500; dz += 8)
        for (float dx = -1500; dx <= 1500; dx += 8)
            if (dx * dx + dz * dz < nearest && PanauHeight(x + dx, z + dz) > 201.0f)
                nearest = dx * dx + dz * dz, landX = x + dx, landZ = z + dz;
    const float length = std::max(std::sqrt(nearest), 1.0f);
    const float cx = landX + (landX - x) / length * back, cz = landZ + (landZ - z) / length * back;
    return {cx, std::max(PanauHeight(cx, cz), 200.0f) + up, cz};
}

std::deque<std::string> panauNames;

/// <summary>A shot of the game's world from camera towards target, at midday or under the named light.</summary>
Shot Panau(const char* name, Float3 camera, Float3 target, const char* light)
{
    panauNames.push_back(std::string("panau-") + name + "-" + light);
    const Float3 forward = target - camera;
    Shot setting{"", camera, forward, 60, {0.4f, 0.8f, 0.5f}, kSunColor, kSkyTop, kSkyHorizon, 5.0f, 0, 0, 0, 100.0,
        PanauHeight, target.x, target.z, 3000};
    setting.name = panauNames.back().c_str();
    setting.map = &panau;
    const Float3 ahead = Normalize({forward.x, 0.0f, forward.z});
    if (!std::strcmp(light, "sunset"))
    {
        setting.sun = {ahead.x, 0.08f, ahead.z};
        setting.sunColor = {1.6f, 0.8f, 0.35f};
        setting.skyTop = {0.12f, 0.15f, 0.3f};
        setting.skyHorizon = {0.55f, 0.38f, 0.3f};
        setting.fogColor = {0.45f, 0.3f, 0.25f};
        setting.waterColor = {0.03f, 0.05f, 0.06f};
    }
    else if (!std::strcmp(light, "night"))
    {
        setting.sun = {ahead.x, -0.15f, ahead.z};
        setting.sunColor = {0.02f, 0.025f, 0.05f};
        setting.skyTop = {0.02f, 0.025f, 0.06f};
        setting.skyHorizon = {0.07f, 0.075f, 0.12f};
        setting.fogColor = {0.008f, 0.01f, 0.02f};
        setting.waterColor = {0.002f, 0.008f, 0.012f};
    }
    else if (!std::strcmp(light, "overcast"))
    {
        setting.sunColor = {1.2f, 1.2f, 1.25f};
        setting.skyTop = {0.35f, 0.38f, 0.42f};
        setting.skyHorizon = {0.5f, 0.52f, 0.55f};
        setting.fogColor = {0.3f, 0.32f, 0.34f};
        setting.waterColor = {0.01f, 0.04f, 0.05f};
        setting.wind = 10.0f;
    }
    return setting;
}

/// <summary>Bakes the world water map from the installed game once.</summary>
bool BakePanau()
{
    if (!panau.texels.empty())
        return true;
    std::string error;
    using namespace graphics::watermap;
    if (Bake(JC2_GAME, panau, error))
    {
        // Stock heights on a flat patch and the isolated ridge that shared edges could not place.
        const auto height = [](int x, int z) { return panau.texels[(z * kSize + x) * 4]; };
        if (panau.patches == 4096 &&
            std::abs(height(10 * 32, 17 * 32) - Metres(5053)) < 0.001f &&
            std::abs(height(18 * 32, 32 * 32) - Metres(4888)) < 0.001f &&
            std::abs(height(18 * 32 + 4, 32 * 32 + 17) - Metres(5289)) < 0.01f)
            return true;
        panau.texels.clear();
        error = "unexpected stock terrain heights or patch count";
    }
    std::printf("  Could not bake the water map: %s.\n", error.c_str());
    return false;
}

/// <summary>Writes two images side by side, and a crop of both at twice the size below them.</summary>
void WritePair(const std::string& path, const std::vector<float>& before, const std::vector<float>& after, UINT cropX,
    UINT cropY)
{
    constexpr UINT kCropWidth = kWidth / 2, kCropHeight = kHeight / 4;
    const UINT width = kWidth * 2, height = kHeight + kCropHeight * 2;
    std::vector<float> image(static_cast<size_t>(width) * height * 4);
    for (UINT y = 0; y < kHeight; ++y)
    {
        std::copy_n(&before[y * kWidth * 4], kWidth * 4, &image[y * width * 4]);
        std::copy_n(&after[y * kWidth * 4], kWidth * 4, &image[y * width * 4 + kWidth * 4]);
    }
    for (UINT y = 0; y < kCropHeight * 2; ++y)
        for (UINT x = 0; x < width; ++x)
        {
            const auto& source = x < kCropWidth * 2 ? before : after;
            const UINT sx = cropX + (x % (kCropWidth * 2)) / 2, sy = cropY + y / 2;
            std::copy_n(&source[(static_cast<size_t>(sy) * kWidth + sx) * 4], 4,
                &image[(static_cast<size_t>(kHeight + y) * width + x) * 4]);
        }
    WriteImage(path, image, width);
}

/// <summary>Distant grass grows on the grassy land between the game's own grass and the setting's reach, and nowhere
/// past it. Writes each shot without and with the grass side by side.</summary>
/// <remarks>Shots stand on grassland in the game's world with Height Fog on in both images. The grass may change no
/// pixel past 1 km and must change a visible share of the land between 50 and 700 m, by more than 1% of its
/// brightness.</remarks>
int RenderDistantGrass(const char* folder)
{
    if (!BakePanau())
        return 1;
    int failures = 0;
    graphics::SetCloudClock(37.0f);
    // A grassy plateau in the south east, looking west north west across 800 m of gentle land.
    const Float3 standing{6088.0f, 0, -8888.0f};
    const Float3 eye{standing.x, PanauHeight(standing.x, standing.z) + 1.8f, standing.z};
    const Float3 ahead{-0.924f, 0, 0.383f};
    const Float3 target{eye.x + ahead.x * 400.0f, PanauHeight(eye.x + ahead.x * 400.0f, eye.z + ahead.z * 400.0f), eye.z + ahead.z * 400.0f};
    const Float3 aerial{eye.x - ahead.x * 120.0f, eye.y + 60.0f, eye.z - ahead.z * 120.0f};
    const Shot shots[] = {Panau("grass-standing", eye, target, "midday"), Panau("grass-sunset", eye, target, "sunset"),
        Panau("grass-aerial", aerial, target, "midday"), Panau("grass-overcast", eye, target, "overcast")};
    for (const auto& setting : shots)
    {
        graphics::SceneFilters chosen{};
        chosen.fog = 2;
        auto plain = Prepare(setting);
        DrawWater(setting, plain, false);
        const auto before = DrawScene(setting, plain, chosen);
        chosen.distantGrass = 3;
        auto grown = Prepare(setting);
        DrawWater(setting, grown, false);
        const auto after = DrawScene(setting, grown, chosen);
        if (before.empty() || after.size() != before.size())
        {
            ++failures;
            continue;
        }
        // Distance per pixel from the linear depth of the plain frame.
        const auto depth = Read(plain.linear.texture.Get());
        size_t mid = 0, midChanged = 0, beyond = 0, beyondChanged = 0;
        for (size_t i = 0; i < before.size() / 4; ++i)
        {
            const float d = depth[i];
            const bool changed = std::fabs(Luma(&after[i * 4]) - Luma(&before[i * 4])) > 0.01f * Luma(&before[i * 4]) + 0.001f;
            if (d > 50.0f && d < 700.0f)
                ++mid, midChanged += changed;
            else if (d > 1000.0f && d < 20000.0f)
                ++beyond, beyondChanged += changed;
        }
        const float share = mid ? static_cast<float>(midChanged) / mid : 0.0f;
        std::printf("  %s: distant grass changes %.1f%% of the land between 50 and 700 m and %zu pixels past 1 km.\n",
            setting.name, share * 100.0f, beyondChanged);
        failures += share > 0.05f && beyondChanged == 0 ? 0 : 1;
        if (folder)
            WritePair(std::string(folder) + "/" + (setting.name + 6) + ".bmp", before, after, kWidth / 4,
                kHeight / 2);
    }
    Shot pavement{"grass-pavement", {0, 300, -100}, {0, -0.3f, 1}, 60, {0.4f, 0.8f, 0.5f}, kSunColor,
        kSkyTop, kSkyHorizon, 5, 0, 0, 0, 100.0, [](float, float) { return 220.0f; }, 0, 250, 500};
    pavement.albedo = [](float x, float) {
        // Narrow green stripes on pavement cannot support full grass tufts.
        return x < 0.0f || std::fabs(x - 12.0f) < 1.0f ? Float3{0.18f, 0.28f, 0.1f} : Float3{0.35f, 0.35f, 0.35f};
    };
    graphics::SceneFilters chosen{};
    auto bare = Prepare(pavement);
    const auto before = DrawScene(pavement, bare, chosen);
    chosen.distantGrass = 3;
    auto grown = Prepare(pavement);
    const auto after = DrawScene(pavement, grown, chosen);
    if (before.empty() || after.size() != before.size())
        ++failures;
    else
    {
        const auto depth = Read(bare.linear.texture.Get());
        const auto& lens = bare.camera;
        size_t count[2]{}, changed[2]{};
        for (UINT y = 0; y < kHeight; ++y)
            for (UINT x = 0; x < kWidth; ++x)
            {
                const size_t i = static_cast<size_t>(y) * kWidth + x;
                if (depth[i] < 250.0f || depth[i] > 500.0f)
                    continue;
                const float sx = 2.0f * (x + 0.5f) / kWidth - 1.0f, sy = 1.0f - 2.0f * (y + 0.5f) / kHeight;
                const auto at = pavement.camera + (lens.forward + lens.right * (sx * lens.tanX) + lens.up * (sy * lens.tanY)) * depth[i];
                const int surface = at.x < -4.0f ? 0 : at.x > 4.0f ? 1 : -1;
                if (surface < 0 || std::fabs(at.y - 220.0f) > 1.0f)
                    continue;
                ++count[surface];
                changed[surface] += std::fabs(Luma(&before[i * 4]) - Luma(&after[i * 4])) > 0.002f;
            }
        const double grass = count[0] ? double(changed[0]) / count[0] : 0.0, path = count[1] ? double(changed[1]) / count[1] : 0.0;
        std::printf("  grass-pavement: changed %.2f%% of grass and %.2f%% of pavement.\n", grass * 100.0, path * 100.0);
        failures += count[1] > 1000 && grass > 0.05 && path < 0.0002 ? 0 : 1;
        if (folder)
            WritePair(std::string(folder) + "/pavement.bmp", before, after, kWidth / 4, kHeight / 2);
    }
    graphics::SetCloudClock(-1.0f);
    return failures;
}

/// <summary>Bakes the world's lights from the installed game once and publishes them to the scene.</summary>
bool BakeLights(std::vector<graphics::lights::Light>& out)
{
    static graphics::lights::Set set;
    if (set.lights.empty())
    {
        std::string error;
        if (!graphics::lights::Bake(JC2_GAME, set, error))
        {
            std::printf("  Could not bake the distant lights: %s.\n", error.c_str());
            return false;
        }
        std::printf("  Baked %zu distant lights from %d location files in %.1f s.\n", set.lights.size(), set.files,
            set.seconds);
        graphics::lights::Publish(set);
    }
    out = set.lights;
    return true;
}

/// <summary>Distant lights glow over a lit town seen from a hill at night and draw nothing by day. Writes each shot
/// without and with the lights side by side.</summary>
/// <remarks>The bake must find thousands of lights, most within 30 m of the ground under them. The shots look at the
/// densest 500 m square of lights from 1.5 km away and 300 m up. At night the lights must brighten pixels past 250 m and
/// none nearer than 100 m; at midday they may change no pixel.</remarks>
int RenderDistantLights(const char* folder)
{
    std::vector<graphics::lights::Light> found;
    if (!BakePanau() || !BakeLights(found))
        return 1;
    int failures = found.size() > 2000 ? 0 : 1;
    // The lights sit on the terrain the water map baked.
    size_t grounded = 0;
    std::map<std::pair<int, int>, int> cells;
    for (const auto& light : found)
    {
        grounded += std::fabs(light.position[1] - PanauHeight(light.position[0], light.position[2])) < 30.0f;
        ++cells[{static_cast<int>(std::floor(light.position[0] / 500.0f)), static_cast<int>(std::floor(light.position[2] / 500.0f))}];
    }
    const float onGround = static_cast<float>(grounded) / found.size();
    const auto densest = std::max_element(cells.begin(), cells.end(), [](auto& a, auto& b) { return a.second < b.second; });
    const Float3 town{densest->first.first * 500.0f + 250.0f, 0, densest->first.second * 500.0f + 250.0f};
    std::printf("  %.0f%% of the lights sit within 30 m of the ground; the densest square holds %d at %.0f, %.0f.\n",
        onGround * 100.0f, densest->second, town.x, town.z);
    failures += onGround > 0.6f ? 0 : 1;
    const Float3 target{town.x, PanauHeight(town.x, town.z), town.z};
    // Stand off to the south east on whichever side is higher ground.
    Float3 eye{town.x + 1060.0f, 0, town.z + 1060.0f};
    eye.y = std::max(PanauHeight(eye.x, eye.z), target.y) + 300.0f;
    graphics::SetCloudClock(37.0f);
    for (const char* light : {"night", "midday"})
    {
        const auto setting = Panau("lights", eye, target, light);
        graphics::SceneFilters chosen{};
        chosen.fog = 2;
        auto plain = Prepare(setting);
        DrawWater(setting, plain, false);
        const auto before = DrawScene(setting, plain, chosen);
        chosen.distantLights = 2;
        auto lit = Prepare(setting);
        DrawWater(setting, lit, false);
        const auto after = DrawScene(setting, lit, chosen);
        if (before.empty() || after.size() != before.size())
        {
            ++failures;
            continue;
        }
        const auto depth = Read(plain.linear.texture.Get());
        size_t distant = 0, close = 0;
        for (size_t i = 0; i < before.size() / 4; ++i)
        {
            const bool brighter = Luma(&after[i * 4]) > Luma(&before[i * 4]) + 0.01f;
            distant += brighter && depth[i] > 250.0f;
            close += brighter && depth[i] < 100.0f;
        }
        std::printf("  %s: distant lights brighten %zu pixels past 250 m and %zu nearer than 100 m.\n", setting.name, distant,
            close);
        const bool night = !std::strcmp(light, "night");
        failures += (night ? distant > 200 : distant == 0) && close == 0 ? 0 : 1;
        if (folder)
            WritePair(std::string(folder) + "/lights-" + light + ".bmp", before, after, kWidth / 3, kHeight / 3);
    }
    graphics::SetCloudClock(-1.0f);
    return failures;
}

LpFarTrafficV1 showcaseTraffic{};
std::vector<LpFarVehicleV1> showcaseVehicles;

const LpFarTrafficV1* __cdecl ShowcaseTraffic()
{
    return &showcaseTraffic;
}

/// <summary>Far traffic drawn from a list laid out as Living Panau's export: paint cards by day, head and tail lights at
/// night. Writes each shot without and with the traffic side by side.</summary>
/// <remarks>Forty vehicles stand on the terrain 300 to 1,470 m ahead of a camera 40 m over grassland, alternate ones
/// facing the camera. Traffic must change at least 30 pixels in both shots and none nearer than 250 m, and at night
/// brighten at least 5 pixels mostly red, the tail lights.</remarks>
int RenderFarTraffic(const char* folder)
{
    if (!BakePanau())
        return 1;
    int failures = 0;
    graphics::SetCloudClock(37.0f);
    const Float3 standing{6088.0f, 0, -8888.0f};
    const Float3 ahead{-0.924f, 0, 0.383f};
    const Float3 side{-ahead.z, 0, ahead.x};
    const Float3 eye{standing.x, PanauHeight(standing.x, standing.z) + 40.0f, standing.z};
    constexpr std::uint32_t kPaints[] = {0xC0C0C0, 0x202020, 0xA01010, 0x1040A0, 0xF0F0F0};
    showcaseVehicles.clear();
    for (std::uint32_t i = 0; i < 40; ++i)
    {
        const float along = 300.0f + static_cast<float>(i) * 30.0f;
        const float lane = (i & 1 ? 3.0f : -3.0f) + 40.0f * std::sin(static_cast<float>(i) * 0.3f);
        const Float3 at = Float3{eye.x, 0, eye.z} + ahead * along + side * lane;
        const Float3 toward = i & 1 ? ahead : ahead * -1.0f;
        LpFarVehicleV1 vehicle{};
        vehicle.position[0] = at.x;
        vehicle.position[1] = PanauHeight(at.x, at.z);
        vehicle.position[2] = at.z;
        vehicle.forward[0] = toward.x;
        vehicle.forward[2] = toward.z;
        vehicle.speed = 15.0f;
        vehicle.fade = 1.0f;
        vehicle.colour = kPaints[i % std::size(kPaints)];
        vehicle.kind = i % 7 == 0 ? LP_FAR_KIND_MOTORBIKE : LP_FAR_KIND_CAR;
        vehicle.lights = LP_FAR_LIGHTS_ON;
        vehicle.roadClass = 1;
        vehicle.id = i;
        showcaseVehicles.push_back(vehicle);
    }
    const auto count = static_cast<std::uint32_t>(showcaseVehicles.size());
    showcaseTraffic = {1, sizeof(LpFarVehicleV1), 0, count, count, 2000.0f, {eye.x, eye.y, eye.z}, 250.0f,
        showcaseVehicles.data()};
    graphics::SetFarTrafficSource(&ShowcaseTraffic);
    const Float3 look = Float3{eye.x, 0, eye.z} + ahead * 900.0f;
    const Float3 target{look.x, PanauHeight(look.x, look.z), look.z};
    for (const char* light : {"night", "midday"})
    {
        const auto setting = Panau("traffic", eye, target, light);
        graphics::SceneFilters chosen{};
        chosen.fog = 2;
        auto plain = Prepare(setting);
        DrawWater(setting, plain, false);
        const auto before = DrawScene(setting, plain, chosen);
        chosen.farTraffic = true;
        auto busy = Prepare(setting);
        DrawWater(setting, busy, false);
        const auto after = DrawScene(setting, busy, chosen);
        if (before.empty() || after.size() != before.size())
        {
            ++failures;
            continue;
        }
        const auto depth = Read(plain.linear.texture.Get());
        size_t changed = 0, close = 0, red = 0;
        for (size_t i = 0; i < before.size() / 4; ++i)
        {
            const float* a = &before[i * 4];
            const float* b = &after[i * 4];
            const bool differs = std::fabs(Luma(b) - Luma(a)) > 0.01f * Luma(a) + 0.002f;
            changed += differs;
            close += differs && depth[i] < 250.0f;
            red += differs && b[0] - a[0] > 2.0f * (b[1] - a[1]) && b[0] - a[0] > 0.01f;
        }
        std::printf("  %s: far traffic changes %zu pixels, %zu nearer than 250 m, %zu brighter in red.\n", setting.name,
            changed, close, red);
        const bool night = !std::strcmp(light, "night");
        failures += changed >= 30 && close == 0 && (!night || red >= 5) ? 0 : 1;
        if (folder)
            WritePair(std::string(folder) + "/traffic-" + light + ".bmp", before, after, kWidth / 3, kHeight / 3);
    }
    graphics::SetFarTrafficSource(nullptr);
    graphics::SetCloudClock(-1.0f);
    return failures;
}

void CaptureGeometry(const Frame& frame)
{
    graphics::BeginSubmergedDepth(true);
    auto& capture = graphics::shaders::submerged;
    graphics::shaders::depthWidth = kWidth;
    graphics::shaders::depthHeight = kHeight;
    capture.Bind(device.Get(), frame.depthView.Get());
    capture.draws = 100;
    capture.Bind(device.Get(), nullptr);
}

/// <summary>A foreground object in the lower half must not stretch across the surface above.</summary>
int SurfaceReflection(Float3 eye)
{
    const auto shot = Panau("reflection", eye, eye + Float3{40, 5, 30}, "midday");
    graphics::SceneFilters chosen{};
    chosen.underwater = true;
    chosen.fog = 1;
    const auto render = [&](float value) {
        auto frame = Prepare(shot);
        const float distance[]{8, 0, 0, 0};
        device->ClearRenderTargetView(frame.linear.target.Get(), distance);
        std::vector<float> pixels(kWidth * kHeight * 4, 0.1f);
        std::fill(pixels.begin() + pixels.size() / 2, pixels.end(), value);
        device->UpdateSubresource(frame.color.texture.Get(), 0, nullptr, pixels.data(), kWidth * 16, 0);
        return DrawScene(shot, frame, chosen);
    };
    const auto dark = render(0.1f), bright = render(0.9f);
    if (dark.empty() || dark.size() != bright.size())
        return 1;
    float peak = 0;
    for (size_t i = 0; i < dark.size() / 2; i += 4)
        peak = std::max(peak, std::fabs(Luma(&bright[i]) - Luma(&dark[i])));
    std::printf("  Foreground leakage into the surface: %.4f.\n", peak);
    return peak > 0.001f;
}

/// <summary>A displaced geometry edge must follow the swimmer in the final colour image.</summary>
int SwimmerEdge(Float3 eye)
{
    const auto shot = Panau("swimmer-edge", eye, eye + Float3{40, 0, 30}, "midday");
    graphics::SceneFilters chosen{};
    chosen.underwater = true;
    chosen.fog = 1;
    const auto render = [&](int offset) {
        auto frame = Prepare(shot);
        std::vector<float> pixels(kWidth * kHeight * 4, 0.08f);
        std::vector<float> depth(kWidth * kHeight, 2.0f);
        for (int y = 0; y < int(kHeight); ++y)
        {
            const int mid = y * kWidth + kWidth / 2;
            std::fill_n(pixels.begin() + mid * 4, kWidth * 2, 0.32f);
            std::fill_n(depth.begin() + mid + offset, kWidth / 2 - offset, 45.0f);
        }
        device->UpdateSubresource(frame.color.texture.Get(), 0, nullptr, pixels.data(), kWidth * 16, 0);
        device->UpdateSubresource(frame.linear.texture.Get(), 0, nullptr, depth.data(), kWidth * 4, 0);
        return DrawScene(shot, frame, chosen);
    };
    const auto aligned = render(0);
    if (aligned.empty())
        return 1;
    double error = 0;
    for (int offset : {-2, 2})
    {
        const auto shifted = render(offset);
        if (shifted.empty())
            return 1;
        for (int y = kHeight / 3; y < int(kHeight * 2 / 3); ++y)
            for (int x = -2; x < 2; ++x)
            {
                const int blue = (y * kWidth + kWidth / 2 + x) * 4 + 2;
                error += std::fabs(aligned[blue] - shifted[blue]);
            }
    }
    error /= 8 * (kHeight / 3);
    std::printf("  Swimmer outline mean blue error %.5f.\n", error);
    return error > 0.01;
}

/// <summary>Looking up from under the sea with the sea surface drawn, as the game draws it over the scene.</summary>
/// <remarks>Writes each view with its contrast boosted. No five rows' medians may all be darker than both rows 16 px
/// beyond them by more than 12% of their mean: a dark band across the view. A view drawn while the game skips its depth pass
/// must keep its median brightness within a third of the same view with depth.</remarks>
int RenderUnderwaterUp(const char* folder)
{
    if (!BakePanau())
        return 1;
    int failures = 0;
    const Float3 island{-1504, 210, 896};
    Float3 deep{island.x - 900, 185, island.z - 700};
    while (deep.x > island.x - 6000 && PanauHeight(deep.x, deep.z) > 165.0f)
        deep.x -= 100;
    graphics::SetCloudClock(37.0f);
    failures += SwimmerEdge({deep.x, 196.0f, deep.z});
    failures += SurfaceReflection({deep.x, 199.4f, deep.z});
    for (const char* light : {"midday", "sunset", "night"})
        for (const float pitch : {0.15f, 0.5f, 1.2f})
            for (const float down : {0.6f, 4.0f})
            {
                const Float3 eye{deep.x, 200.0f - down, deep.z};
                char name[64];
                std::snprintf(name, sizeof(name), "up-%.1f-%.1f", pitch, down);
                auto shot = Panau(name, eye, eye + Float3{40, 40 * pitch, 30}, light);
                graphics::SceneFilters chosen{};
                chosen.fog = 1;
                chosen.underwater = true;
                // Each view follows a frame above the sea, so the sky history holds the sky.
                const auto render = [&](bool stale) {
                    auto above = shot;
                    above.camera.y = 205.0f;
                    auto primed = Prepare(above);
                    DrawScene(above, primed, chosen, true);
                    auto frame = Prepare(shot);
                    DrawWater(shot, frame, false);
                    if (stale)
                    {
                        CaptureGeometry(frame);
                        failures += !graphics::SubmergedDepth();
                        device->ClearDepthStencilView(frame.depthView.Get(), D3D10_CLEAR_DEPTH, 0.0f, 0);
                    }
                    staleDepth = stale;
                    auto drawn = DrawScene(shot, frame, chosen, true);
                    staleDepth = false;
                    graphics::BeginSubmergedDepth(false);
                    failures += graphics::SubmergedDepth() != nullptr;
                    delete graphics::scene::resources;
                    graphics::scene::resources = nullptr;
                    return drawn;
                };
                if (down == 4.0f && !std::strcmp(light, "midday"))
                {
                    // A two-tone swimmer spans the centre of the view, in front of the surface.
                    for (bool recover : {false, true})
                    {
                        auto frame = Prepare(shot);
                        const UINT mid = kWidth / 2;
                        std::vector<float> bands(kWidth * kHeight * 4);
                        for (UINT y = 0; y < kHeight; ++y)
                            for (UINT x = 0; x < kWidth; ++x)
                                std::fill_n(&bands[(y * kWidth + x) * 4], 4, x < mid ? 0.1f : 0.7f);
                        device->UpdateSubresource(frame.color.texture.Get(), 0, nullptr, bands.data(), kWidth * 16, 0);
                        device->ClearDepthStencilView(frame.depthView.Get(), D3D10_CLEAR_DEPTH, kNear / 2.0f - kFarTerm, 0);
                        if (recover)
                            CaptureGeometry(frame);
                        staleDepth = true;
                        const auto result = DrawScene(shot, frame, chosen);
                        staleDepth = false;
                        graphics::BeginSubmergedDepth(false);
                        if (result.empty())
                        {
                            ++failures;
                            continue;
                        }
                        for (UINT y = kHeight / 4; y < kHeight * 3 / 4; y += 8)
                        {
                            float contrast = 0;
                            for (UINT x = 1; x <= 32; ++x)
                                contrast += Luma(&result[(y * kWidth + mid + x) * 4]) -
                                    Luma(&result[(y * kWidth + mid - x) * 4]);
                            failures += contrast / 32 < 0.25f;
                        }
                    }
                }
                const auto image = render(false);
                if (image.empty())
                {
                    ++failures;
                    continue;
                }
                // Each row's median, so the scattered bright specks do not count.
                std::vector<float> rows(kHeight), row(kWidth);
                for (UINT y = 0; y < kHeight; ++y)
                {
                    for (UINT x = 0; x < kWidth; ++x)
                        row[x] = Luma(&image[(static_cast<size_t>(y) * kWidth + x) * 4]);
                    std::nth_element(row.begin(), row.begin() + kWidth / 2, row.end());
                    rows[y] = row[kWidth / 2];
                }
                int band = -1;
                float worst = 0;
                // A band: five rows in a row each darker than both rows 16 px beyond the band.
                for (UINT y = 18; y + 18 < kHeight; ++y)
                {
                    const float around = 0.5f * (rows[y - 18] + rows[y + 18]);
                    float dip = 1e9f;
                    for (UINT k = y - 2; k <= y + 2; ++k)
                        dip = std::min(dip, std::min(rows[y - 18], rows[y + 18]) - rows[k]);
                    if (dip > 0.12f * around + 1e-4f && dip / std::max(around, 1e-4f) > worst)
                        worst = dip / std::max(around, 1e-4f), band = static_cast<int>(y);
                }
                const auto guessed = render(true);
                // Medians keep isolated glints and specks from dominating the comparison.
                const auto median = [](const std::vector<float>& pixels) {
                    std::vector<float> lumas(pixels.size() / 4);
                    for (size_t i = 0; i < lumas.size(); ++i)
                        lumas[i] = Luma(&pixels[i * 4]);
                    std::nth_element(lumas.begin(), lumas.begin() + lumas.size() / 2, lumas.end());
                    return lumas.empty() ? 0.0 : static_cast<double>(lumas[lumas.size() / 2]);
                };
                const double fresh = median(image);
                const double ratio = fresh > 0 && guessed.size() == image.size() ? median(guessed) / fresh : 0;
                std::printf("  %s: %s; recovered depth %.0f%% as bright.\n", shot.name,
                    band < 0 ? "no dark band" : "a dark band", ratio * 100.0);
                failures += ratio > 0.67 && ratio < 1.5 ? 0 : 1;
                if (band >= 0)
                    std::printf("    Rows around %d are %.0f%% darker than the rows beyond them.\n", band, worst * 100.0f);
                failures += band < 0 ? 0 : 1;
                if (folder)
                {
                    float peak = 1e-4f;
                    for (size_t i = 0; i < image.size() / 4; ++i)
                        peak = std::max(peak, Luma(&image[i * 4]));
                    auto boosted = image;
                    for (size_t i = 0; i < boosted.size(); ++i)
                        if (i % 4 != 3)
                            boosted[i] = std::sqrt(std::min(boosted[i] / peak, 1.0f));
                    WriteImage(std::string(folder) + "/" + (shot.name + 6) + ".bmp", boosted);
                }
            }
    graphics::SetCloudClock(-1.0f);
    return failures;
}

/// <summary>Wet ground in heavy rain under a concrete deck 6 m above flat ground, and on Panau's hills.</summary>
/// <remarks>Against the same view dry, after frames looking up at the deck: the deck's underside and the ground under it
/// must stay as they were, and the open ground must turn wet. Writes dry and wet side by side, and the hills wet.</remarks>
int RenderWetGround(const char* folder)
{
    int failures = 0;
    graphics::SetCloudClock(37.0f);
    graphics::SceneFilters chosen{};
    chosen.precipitation = 1;
    const Float3 forwards[]{{1.0f, 0.12f, 0.25f}, {1.0f, -0.25f, 0.15f}};
    for (int v = 0; v < 2; ++v)
    {
        auto shot = RainOnBeach();
        shot.name = v ? "wet-deck-ground" : "wet-deck-under";
        shot.height = [](float, float) { return 206.0f; };
        shot.camera = {-12.0f, 207.7f, -2.0f};
        shot.forward = forwards[v];
        shot.boxes = {{{-30.0f, 212.0f, -8.0f}, {30.0f, 213.0f, 8.0f}}, {{-1.0f, 206.0f, -1.0f}, {1.0f, 212.0f, 1.0f}}};
        shotWetness = 0.0f;
        auto dryFrame = Prepare(shot);
        const auto dry = DrawScene(shot, dryFrame, chosen);
        shotWetness = 1.0f;
        // The deck seen overhead a moment before, as on the walk in.
        for (const Float3 look : {Float3{1.0f, 0.6f, 0.0f}, Float3{0.3f, 1.0f, 0.6f}, Float3{0.3f, 1.0f, -0.6f}})
        {
            auto above = shot;
            above.forward = look;
            auto aboveFrame = Prepare(above);
            DrawScene(above, aboveFrame, chosen, true);
        }
        auto wetFrame = Prepare(shot);
        const auto wet = DrawScene(shot, wetFrame, chosen, true);
        delete graphics::scene::resources;
        graphics::scene::resources = nullptr;
        shotWetness = -1.0f;
        if (dry.empty() || wet.size() != dry.size())
        {
            ++failures;
            continue;
        }
        const auto depth = Read(wetFrame.linear.texture.Get());
        const auto& lens = wetFrame.camera;
        size_t count[3]{}, changed[3]{};
        for (UINT y = 0; y < kHeight; ++y)
            for (UINT x = 0; x < kWidth; ++x)
            {
                const size_t i = static_cast<size_t>(y) * kWidth + x;
                const float sx = (x + 0.5f) / kWidth * 2.0f - 1.0f, sy = 1.0f - (y + 0.5f) / kHeight * 2.0f;
                const Float3 at = shot.camera + (lens.forward + lens.right * (sx * lens.tanX) + lens.up * (sy * lens.tanY)) * depth[i];
                int kind = -1;
                if (std::fabs(at.y - 212.0f) < 0.05f)
                    kind = 0;
                else if (std::fabs(at.y - 206.0f) < 0.05f)
                    kind = std::fabs(at.x) < 27.0f && std::fabs(at.z) < 5.0f ? 1 : std::fabs(at.x) > 36.0f || std::fabs(at.z) > 14.0f ? 2 : -1;
                if (kind < 0)
                    continue;
                ++count[kind];
                const float before = Luma(&dry[i * 4]), after = Luma(&wet[i * 4]);
                changed[kind] += std::fabs(after - before) > 0.04f * before + 0.002f ? 1 : 0;
            }
        const char* names[]{"the deck's underside", "the ground under the deck", "the open ground"};
        for (int k = 0; k < 3; ++k)
            if (count[k])
                std::printf("  %s: rain wets %.1f%% of %s.\n", shot.name, 100.0 * changed[k] / count[k], names[k]);
        const auto share = [&](int k) { return count[k] ? double(changed[k]) / count[k] : 0.0; };
        failures += share(0) < 0.03 && share(1) < 0.1 && (v == 0 || (count[2] > 1000 && share(2) > 0.3)) ? 0 : 1;
        if (folder)
        {
            WriteImage(std::string(folder) + "/" + shot.name + "-dry.bmp", dry);
            WriteImage(std::string(folder) + "/" + shot.name + "-wet.bmp", wet);
        }
    }
    if (BakePanau())
    {
        const Float3 eye{-1504, PanauHeight(-1504, 896) + 25.0f, 896};
        auto shot = Panau("wet-hills", eye, eye + Float3{60, -9, 40}, "midday");
        shot.rain = 1.0f;
        shot.sunColor = {1.2f, 1.2f, 1.3f};
        shot.skyTop = {0.3f, 0.33f, 0.38f};
        shot.skyHorizon = {0.45f, 0.48f, 0.52f};
        shotWetness = 0.0f;
        auto dryFrame = Prepare(shot);
        const auto dry = DrawScene(shot, dryFrame, chosen);
        shotWetness = 1.0f;
        auto frame = Prepare(shot);
        const auto wet = DrawScene(shot, frame, chosen);
        shotWetness = -1.0f;
        if (dry.empty() || wet.size() != dry.size())
            ++failures;
        else
        {
            // Steep ground stays as dry far away as near by, rather than turning wet in a band past 40 m.
            const auto depth = Read(frame.linear.texture.Get());
            const auto& lens = frame.camera;
            size_t count[2]{}, changed[2]{};
            for (UINT y = 0; y < kHeight; ++y)
                for (UINT x = 0; x < kWidth; ++x)
                {
                    const size_t i = static_cast<size_t>(y) * kWidth + x;
                    const float sx = (x + 0.5f) / kWidth * 2.0f - 1.0f, sy = 1.0f - (y + 0.5f) / kHeight * 2.0f;
                    const Float3 at = shot.camera + (lens.forward + lens.right * (sx * lens.tanX) + lens.up * (sy * lens.tanY)) * depth[i];
                    const float dx = PanauHeight(at.x + 2.0f, at.z) - PanauHeight(at.x - 2.0f, at.z);
                    const float dz = PanauHeight(at.x, at.z + 2.0f) - PanauHeight(at.x, at.z - 2.0f);
                    const float up = 4.0f / std::sqrt(dx * dx + dz * dz + 16.0f);
                    const int bin = depth[i] < 35.0f ? 0 : depth[i] > 45.0f && depth[i] < 150.0f ? 1 : -1;
                    if (bin < 0 || up > 0.86f || std::fabs(at.y - PanauHeight(at.x, at.z)) > 1.0f)
                        continue;
                    ++count[bin];
                    changed[bin] += std::fabs(Luma(&wet[i * 4]) - Luma(&dry[i * 4])) > 0.04f * Luma(&dry[i * 4]) + 0.002f;
                }
            const double nearShare = count[0] ? double(changed[0]) / count[0] : 0.0;
            const double farShare = count[1] ? double(changed[1]) / count[1] : 0.0;
            std::printf("  wet-hills: rain wets %.1f%% of steep ground within 35 m (%zu px) and %.1f%% at 45 to 150 m (%zu px).\n",
                nearShare * 100.0, count[0], farShare * 100.0, count[1]);
            failures += count[1] > 500 && farShare < 0.1 && nearShare < 0.2 ? 0 : 1;
        }
        if (folder && !wet.empty())
        {
            WriteImage(std::string(folder) + "/wet-hills-dry.bmp", dry);
            WriteImage(std::string(folder) + "/wet-hills.bmp", wet);
        }
    }
    graphics::SetCloudClock(-1.0f);
    return failures;
}

/// <summary>Clouds at night under a blue night sky, with and without a weather mod's grey fog colour.</summary>
/// <remarks>Writes the sky without and with the clouds side by side. Cloud pixels must keep at least 90% of the sky's blue
/// share, 85% under the grey fog, and stay under twice its brightness, rather than reading as lit grey.</remarks>
int RenderNightClouds(const char* folder)
{
    if (!BakePanau())
        return 1;
    int failures = 0;
    const Float3 eye{-1504, PanauHeight(-1504, 896) + 30.0f, 896};
    for (const bool fogged : {false, true})
    {
        auto shot = Panau(fogged ? "night-clouds-fog" : "night-clouds", eye, eye + Float3{60, 18, 40}, "night");
        shot.skyTop = {0.03f, 0.06f, 0.16f};
        shot.skyHorizon = {0.06f, 0.1f, 0.22f};
        shot.sunColor = {0.41f, 0.69f, 1.0f};
        sentWeather = {};
        if (fogged)
        {
            sentWeather.fogColor[0] = 0.8f, sentWeather.fogColor[1] = 0.81f, sentWeather.fogColor[2] = 0.82f;
            sentWeather.fogColorWeight = 1.0f;
        }
        graphics::SetCloudClock(37.0f);
        graphics::SceneFilters chosen{};
        chosen.fog = 1;
        auto plain = Prepare(shot);
        const auto sky = DrawScene(shot, plain, chosen);
        chosen.clouds = 2;
        auto clouded = Prepare(shot);
        const auto with = DrawScene(shot, clouded, chosen);
        graphics::SetCloudClock(-1.0f);
        sentWeather = {};
        if (sky.empty() || with.size() != sky.size())
        {
            ++failures;
            continue;
        }
        double skySum[3]{}, cloudSum[3]{};
        size_t skyCount = 0, cloudCount = 0;
        const auto depth = Read(plain.linear.texture.Get());
        for (size_t i = 0; i < sky.size() / 4; ++i)
        {
            if (depth[i] < 40000.0f)
                continue;
            const bool cloud = std::fabs(Luma(&with[i * 4]) - Luma(&sky[i * 4])) > 0.1f * Luma(&sky[i * 4]) + 0.002f;
            for (int c = 0; c < 3; ++c)
                (cloud ? cloudSum : skySum)[c] += (cloud ? with : sky)[i * 4 + c];
            ++(cloud ? cloudCount : skyCount);
        }
        const auto share = [](const double* sum) { return sum[2] / std::max(sum[0] + sum[1] + sum[2], 1e-9); };
        const auto luma = [](const double* sum, size_t n) {
            return (0.2126 * sum[0] + 0.7152 * sum[1] + 0.0722 * sum[2]) / std::max<double>(static_cast<double>(n), 1.0);
        };
        const double skyBlue = share(skySum), cloudBlue = share(cloudSum);
        const double skyLuma = luma(skySum, skyCount), cloudLuma = luma(cloudSum, cloudCount);
        std::printf("  %s: clouds cover %zu sky pixels, blue share %.2f against the sky's %.2f, brightness %.3f against %.3f.\n",
            shot.name, cloudCount, cloudBlue, skyBlue, cloudLuma, skyLuma);
        failures += cloudCount > 1000 && cloudBlue >= (fogged ? 0.85 : 0.9) * skyBlue && cloudLuma < 2.0 * skyLuma ? 0 : 1;
        if (folder)
        {
            auto boostedSky = sky, boostedWith = with;
            for (auto* image : {&boostedSky, &boostedWith})
                for (size_t i = 0; i < image->size(); ++i)
                    if (i % 4 != 3)
                        (*image)[i] = std::min((*image)[i] * 3.0f, 1.0f);
            WritePair(std::string(folder) + "/" + (shot.name + 6) + ".bmp", boostedSky, boostedWith, kWidth / 4, kHeight / 4);
        }
    }
    return failures;
}

/// <summary>Wake constants for a source at head moving along heading at speed in metres per second.</summary>
/// <remarks>Sixteen samples a quarter second apart, as the wake tracker keeps them.</remarks>
std::vector<float> Trail(Float3 head, Float3 heading, float speed, float halfWidth)
{
    constexpr int kCount = 16;
    constexpr float kStep = 0.25f;
    const Float3 along = Normalize({heading.x, 0.0f, heading.z});
    std::vector<float> wake(68);
    for (int i = 0; i < kCount; ++i)
    {
        const Float3 at = head - along * (speed * kStep * i);
        std::copy_n(std::initializer_list<float>{at.x, at.z, kStep * i, speed}.begin(), 4, &wake[i * 4]);
    }
    const float lifetime = kCount * kStep;
    std::copy_n(std::initializer_list<float>{static_cast<float>(kCount), halfWidth,
        speed * lifetime * 1.35f + halfWidth * 4.0f + 4.0f, lifetime}.begin(), 4, &wake[64]);
    return wake;
}

/// <summary>Draws a shot from under the sea with the enhanced underwater view and returns its mean colour.</summary>
/// <remarks>The horizon sky is gathered from just above the surface first, as the game shows it before a dive.
/// Writes the image.</remarks>
int UnderwaterMean(const Shot& setting, const char* folder, float (&mean)[3])
{
    graphics::SceneFilters chosen{};
    chosen.fog = 1;
    chosen.underwater = true;
    auto above = setting;
    above.camera.y = 205.0f;
    auto primed = Prepare(above);
    DrawScene(above, primed, chosen, true);
    auto frame = Prepare(setting);
    const auto image = DrawScene(setting, frame, chosen, true);
    delete graphics::scene::resources;
    graphics::scene::resources = nullptr;
    if (image.empty())
        return 1;
    if (folder)
        WriteImage(std::string(folder) + "/underwater-" + setting.name + ".bmp", image);
    double sum[3]{};
    for (size_t i = 0; i < image.size() / 4; ++i)
        for (int c = 0; c < 3; ++c)
            sum[c] += image[i * 4 + c];
    for (int c = 0; c < 3; ++c)
        mean[c] = static_cast<float>(sum[c] / (image.size() / 4));
    std::printf("  %s under water: mean %.4f %.4f %.4f.\n", setting.name, mean[0], mean[1], mean[2]);
    return 0;
}

/// <summary>Draws the shot's water and returns its mean colour and the mean of its chroma over luma.</summary>
int WaterMean(const Shot& setting, const char* folder, float (&mean)[3], float& chroma)
{
    auto frame = Prepare(setting);
    const auto image = DrawWater(setting, frame, false);
    auto masked = Prepare(setting);
    const auto mask = DrawWater(setting, masked, true);
    if (image.empty() || mask.empty())
        return 1;
    if (folder)
        WriteImage(std::string(folder) + "/water-" + setting.name + ".bmp", image);
    double sum[3]{}, colourful = 0;
    int count = 0;
    for (size_t i = 0; i < mask.size() / 4; ++i)
    {
        if (mask[i * 4] < 0.5f)
            continue;
        const float* p = &image[i * 4];
        for (int c = 0; c < 3; ++c)
            sum[c] += p[c];
        colourful += (std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]})) / std::max(Luma(p), 1e-5f);
        ++count;
    }
    for (int c = 0; c < 3; ++c)
        mean[c] = static_cast<float>(sum[c] / std::max(count, 1));
    chroma = static_cast<float>(colourful / std::max(count, 1));
    std::printf("  %s: %d water pixels, mean %.4f %.4f %.4f, chroma %.2f.\n", setting.name, count, mean[0], mean[1], mean[2],
        chroma);
    return count > 1000 ? 0 : 1;
}

/// <summary>Samples the standard and NVIDIA grids at the same points off Kampung Bahari.</summary>
int CoastalGrid(const char* folder)
{
    const auto grid = Compile(graphics::sources::kWater, "VertexMain", "vs_4_0",
        {{"WATER", "2"}, {"VERTEX", "1"}, {"STANDARD_GRID", "1"}});
    if (!grid) return 1;
    const Float3 beach{-7067, 200, -9984};
    auto setting = Panau("bahari", OnShore(beach.x, beach.z, 2, 2), beach, "midday");
    setting.wind = 5.5f;
    auto frame = Prepare(setting);
    constexpr float span = 128;
    const float x = beach.x - span / 2, z = beach.z - span / 2;
    std::vector<float> world, tile;
    for (int j = 0; j <= 64; ++j)
        for (int i = 0; i <= 64; ++i)
        {
            const float u = i / 64.0f, v = j / 64.0f;
            tile.insert(tile.end(), {u, v});
            world.insert(world.end(), {u * span * 1.005f + x - span * 0.0025f, v * span * 1.005f + z - span * 0.0025f});
        }
    const auto nv = WaterVertices(frame, world);
    frame.vertexConstants[2] = Constants({x, kWater, z, span});
    const auto standard = WaterVertices(frame, tile, grid.Get());
    if (standard.empty() || nv.size() != standard.size()) return 1;
    float error = 0, peak = 0, trough = 0;
    int shallow = 0;
    for (size_t i = 0; i < standard.size(); i += 12)
    {
        const float h = standard[i + 1] * 0.25f;
        if (!std::isfinite(h)) return 1;
        error = std::max(error, std::abs(h - nv[i + 1]));
        if (nv[i + 7] > 0 && nv[i + 7] < 1.25f)
        {
            ++shallow;
            peak = std::max(peak, h);
            trough = std::min(trough, h);
        }
    }
    std::printf("  Bahari 2 m grid: %d shallow points, range %.3f to %.3f m, grid mismatch %.5f m.\n",
        shallow, trough, peak, error);
    if (folder)
    {
        // Meet four standard tiles on the sand, with coarser vertices on the right bank.
        const auto shader = Compile(graphics::sources::kWater, "main", "ps_4_0",
            {{"WATER", "2"}, {"STANDARD_GRID", "1"}});
        ComPtr<ID3D10VertexShader> vs;
        ComPtr<ID3D10PixelShader> ps;
        ComPtr<ID3D10InputLayout> layout;
        const D3D10_INPUT_ELEMENT_DESC xy{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
        if (!shader || FAILED(device->CreateVertexShader(grid->GetBufferPointer(), grid->GetBufferSize(), &vs)) ||
            FAILED(device->CreateInputLayout(&xy, 1, grid->GetBufferPointer(), grid->GetBufferSize(), &layout)) ||
            FAILED(device->CreatePixelShader(shader->GetBufferPointer(), shader->GetBufferSize(), &ps))) return 1;
        Float3 wet = beach, dry = OnShore(beach.x, beach.z, 0, 0);
        for (int i = 0; i < 12; ++i)
        {
            const Float3 mid = (wet + dry) * 0.5f;
            if (PanauHeight(mid.x, mid.z) > kWater) dry = mid;
            else wet = mid;
        }
        setting.camera = {wet.x, kWater + 17, wet.z - 2};
        setting.forward = {0, -17, 2};
        auto shot = Prepare(setting);
        ID3D10RenderTargetView* target = shot.color.target.Get();
        device->OMSetRenderTargets(1, &target, shot.depthView.Get());
        device->OMSetDepthStencilState(pipeline.depthTest.Get(), 0);
        device->VSSetShader(vs.Get());
        device->PSSetShader(ps.Get());
        device->IASetInputLayout(layout.Get());
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (int a : {-1, 0})
        {
            const int cells = a ? 64 : 32;
            std::vector<float> positions;
            for (int j = 0; j < cells; ++j)
                for (int i = 0; i < cells; ++i)
                    for (int corner : {0, 1, 2, 1, 3, 2})
                        positions.insert(positions.end(), {(i + corner % 2) / float(cells), (j + corner / 2) / float(cells)});
            const D3D10_BUFFER_DESC desc{static_cast<UINT>(positions.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
            const D3D10_SUBRESOURCE_DATA init{positions.data(), 0, 0};
            ComPtr<ID3D10Buffer> vb;
            if (FAILED(device->CreateBuffer(&desc, &init, &vb))) return 1;
            ID3D10Buffer* buffer = vb.Get();
            const UINT stride = 8, offset = 0;
            device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
            for (int b : {-1, 0})
            {
                shot.vertexConstants[2] = Constants({wet.x + a * 64, kWater, wet.z + b * 64, 64});
                BindWater(shot);
                device->Draw(static_cast<UINT>(positions.size() / 2), 0);
            }
        }
        device->OMSetRenderTargets(0, nullptr, nullptr);
        UnbindViews();
        WriteImage(std::string(folder) + "/bahari-tiles.bmp", Read(shot.color.texture.Get()));
    }
    return shallow > 10 && peak - trough > 0.12f && error < 0.005f ? 0 : 1;
}

/// <summary>Bakes the world water map from the installed game, then renders a beach and an aerial coastline at
/// midday, sunset, at night and overcast, and an estuary, a river channel and a lake at midday.</summary>
/// <remarks>At night the water is under a tenth as bright as at midday and bluer, with no turquoise left; overcast it
/// is less colourful than at midday.</remarks>
int RenderPanau(const char* folder)
{
    if (!BakePanau())
        return 1;
    size_t water = 0, open = 0;
    for (size_t i = 0; i < panau.texels.size() / 4; ++i)
        water += panau.texels[i * 4] < 200.0f, open += panau.texels[i * 4] < 200.0f && panau.texels[i * 4 + 2] <= 0.0f;
    std::printf("  Baked the water map in %.1f s from %d terrain patches: %.1f%% water, %.1f%% open sea.\n", panau.seconds,
        panau.patches, 100.0 * water / (panau.texels.size() / 4), 100.0 * open / (panau.texels.size() / 4));
    int failures = CoastalGrid(folder);
    const Float3 beach{-13624, 200, -15272}, island{-1504, 210, 896};
    const Float3 coast{island.x - 650, 640, island.z - 650};
    if (folder)
    {
        // Terrain heights of the map, for viewing the bake.
        std::ofstream heights(std::string(folder) + "/water-map-heights.raw", std::ios::binary);
        for (size_t i = 0; i < panau.texels.size() / 4; ++i)
            heights.write(reinterpret_cast<const char*>(&panau.texels[i * 4]), 4);
    }
    float day[3][3]{}, dayChroma[3]{};
    for (const char* light : {"midday", "sunset", "night", "overcast"})
    {
        // Standing at the waterline, a low aerial looking back at the beach, and a high aerial over an island.
        const Shot shots[3]{Panau("beach", OnShore(beach.x, beach.z, 2, 1.8f), beach, light),
            Panau("low", OnShore(beach.x, beach.z, -220, 70), beach, light), Panau("coast", coast, island, light)};
        for (int s = 0; s < 3; ++s)
        {
            float mean[3], chroma;
            failures += WaterMean(shots[s], folder, mean, chroma);
            if (!std::strcmp(light, "midday"))
                std::copy(mean, mean + 3, day[s]), dayChroma[s] = chroma;
            else if (!std::strcmp(light, "night"))
                failures += Luma(mean) < 0.1f * Luma(day[s]) && mean[1] / mean[2] < 0.9f * day[s][1] / day[s][2] ? 0 : 1;
            else if (!std::strcmp(light, "overcast"))
                failures += chroma < dayChroma[s] ? 0 : 1;
        }
    }
    for (const auto& [name, x, z, back, up] : {std::tuple{"estuary", 504.0f, -3128.0f, 30.0f, 8.0f},
             std::tuple{"river", -7992.0f, 7320.0f, 20.0f, 6.0f}, std::tuple{"lake", 52.0f, 6444.0f, 30.0f, 10.0f}})
    {
        float mean[3], chroma;
        failures += WaterMean(Panau(name, OnShore(x, z, back, up), {x, 200, z}, "midday"), folder, mean, chroma);
    }
    // Looking across the deep sea away from the sun from 6 m up, and a swimmer's and a boat's wake seen from behind and above.
    const Float3 offshore{island.x - 900, 206, island.z - 700};
    float mean[3], chroma;
    failures += WaterMean(Panau("away", offshore, offshore + Float3{-40, -10, -50}, "midday"), folder, mean, chroma);
    // Under the sea: over sand a few metres down, in deep water, and just under the surface looking along it, by day
    // and at night. Red is the first light the water takes, and the night is dark.
    {
        // Sand about 6 m down off the beach, and a bed past 35 m out from the island.
        float back = -40;
        while (back > -800 && PanauHeight(OnShore(beach.x, beach.z, back, 0).x, OnShore(beach.x, beach.z, back, 0).z) > 194.0f)
            back -= 20;
        const Float3 sand = OnShore(beach.x, beach.z, back, 0), seaward = OnShore(beach.x, beach.z, back - 40, 0);
        Float3 deep{island.x - 900, 185, island.z - 700};
        while (deep.x > island.x - 6000 && PanauHeight(deep.x, deep.z) > 165.0f)
            deep.x -= 100;
        const Float3 skim{deep.x, 199.6f, deep.z};
        std::printf("  Under the sea: sand bed at %.1f m, deep bed at %.1f m.\n", PanauHeight(sand.x, sand.z),
            PanauHeight(deep.x, deep.z));
        float lit[3][3]{};
        for (const char* light : {"midday", "night"})
        {
            const Shot shots[3]{Panau("under-sand", sand + Float3{0, -2.0f, 0}, seaward + Float3{0, -7, 0}, light),
                Panau("under-deep", deep, deep + Float3{40, 8, 50}, light),
                Panau("under-surface", skim, skim + Float3{50, 1, 40}, light)};
            for (int s = 0; s < 3; ++s)
            {
                float under[3];
                failures += UnderwaterMean(shots[s], folder, under);
                if (light[0] == 'm')
                    std::copy(under, under + 3, lit[s]), failures += under[0] < 0.75f * under[1] ? 0 : 1;
                else
                    failures += Luma(under) < 0.15f * Luma(lit[s]) ? 0 : 1;
            }
        }
    }
    // The beach's waterline from 700 m out at sea, by day and at night.
    for (const char* light : {"midday", "night"})
        failures += WaterMean(Panau("far-shore", OnShore(beach.x, beach.z, -700, 6),
            beach, light), folder, mean, chroma);
    const Float3 swimmer{island.x - 700, 200, island.z - 900}, boat{island.x - 760, 200, island.z - 960};
    for (const auto& [name, head, speed, halfWidth, back, up] : {std::tuple{"swimmer", swimmer, 2.0f, 0.45f, 4.0f, 3.0f},
             std::tuple{"boat", boat, 15.0f, 1.6f, 14.0f, 7.0f}})
    {
        auto shot = Panau(name, head + Float3{-back, up, 0}, head + Float3{back * 0.5f, 0, 0}, "midday");
        shot.wake = Trail(head, {1, 0, 0}, speed, halfWidth);
        // Two other boats crossing ahead, as the nearest of the game's boats leave wakes too.
        if (halfWidth > 1.0f)
            for (const float offset : {25.0f, -30.0f})
            {
                const auto other = Trail(head + Float3{back * 1.5f, 0, offset}, {0.3f, 0, offset > 0 ? -1.0f : 1.0f}, 10.0f,
                    halfWidth);
                shot.wake.insert(shot.wake.end(), other.begin(), other.end());
            }
        failures += WaterMean(shot, folder, mean, chroma);
    }
    return failures;
}
}

/// <summary>Draws a night star field at 1920x1080 with the stock star shaders and a round sprite standing in for the
/// game's, then with STARS 1, and writes both side by side with a crop.</summary>
/// <remarks>Stock stars are 5-pixel discs. The median STARS 1 star must cover at most 5 pixels above a quarter of its peak, keep a
/// bright tail (the brightest 1% of stars at least 4 times the median), and keep the image's total light within 5%
/// when the camera jitters by half a pixel, so TAA sees steady stars.</remarks>
int RenderStars(const char* folder)
{
    constexpr UINT width = 1920, height = 1080, kStars = 4000;
    const float tanY = std::tan(30.0f * 3.14159265f / 180.0f), tanX = tanY * width / height;
    const Float3 forward = Normalize({0.0f, 0.5f, 0.866f}), right{1.0f, 0.0f, 0.0f};
    const Float3 up = Cross(forward, right);
    // Six vertices per star share its position; the vertex index picks the quad corner.
    std::vector<float> vertices;
    std::uint32_t random = 12345u;
    const auto next = [&] {
        random = random * 1664525u + 1013904223u;
        return (random >> 8) / 16777216.0f;
    };
    for (UINT i = 0; i < kStars; ++i)
    {
        Float3 direction{};
        do
            direction = {next() * 2.0f - 1.0f, next() * 2.0f - 1.0f, next() * 2.0f - 1.0f};
        while (Dot(direction, direction) > 1.0f || Dot(direction, direction) < 0.01f || direction.y < -0.05f);
        direction = Normalize(direction) * 1000.0f;
        for (int corner = 0; corner < 6; ++corner)
            vertices.insert(vertices.end(), {direction.x, direction.y, direction.z, 1.0f});
    }
    const auto quad = [&](float jitterX) {
        // Row-vector clip x, y and w per world axis, read as .xyw.
        const float sx = 1.0f / tanX, sy = 1.0f / tanY;
        return std::vector<float>{right.x * sx + forward.x * jitterX, up.x * sy, 0, forward.x,
            right.y * sx + forward.y * jitterX, up.y * sy, 0, forward.y,
            right.z * sx + forward.z * jitterX, up.z * sy, 0, forward.z, 0, 0, 0, 0,
            2.5f * 2.0f / width, 2.5f * 2.0f / height, 0, 0};
    };
    // Stand-in stock sprite: a white disc with a one-texel soft edge.
    constexpr UINT kSprite = 32;
    std::vector<float> sprite(kSprite * kSprite * 4);
    for (UINT y = 0; y < kSprite; ++y)
        for (UINT x = 0; x < kSprite; ++x)
        {
            const float dx = (x + 0.5f) / kSprite * 2.0f - 1.0f, dy = (y + 0.5f) / kSprite * 2.0f - 1.0f;
            const float value = std::clamp((1.0f - std::sqrt(dx * dx + dy * dy)) * kSprite * 0.5f, 0.0f, 1.0f) * 0.8f;
            std::fill_n(&sprite[(y * kSprite + x) * 4], 4, value);
        }
    const D3D10_TEXTURE2D_DESC spriteDesc{kSprite, kSprite, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0},
        D3D10_USAGE_DEFAULT, D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA spriteData{sprite.data(), kSprite * 16, 0};
    ComPtr<ID3D10Texture2D> spriteTexture;
    ComPtr<ID3D10ShaderResourceView> spriteView;
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(vertices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER,
        0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{vertices.data(), 0, 0};
    ComPtr<ID3D10Buffer> vb;
    D3D10_BLEND_DESC blendDesc{};
    blendDesc.BlendEnable[0] = TRUE;
    blendDesc.SrcBlend = D3D10_BLEND_SRC_ALPHA;
    blendDesc.DestBlend = D3D10_BLEND_ONE;
    blendDesc.BlendOp = D3D10_BLEND_OP_ADD;
    blendDesc.SrcBlendAlpha = D3D10_BLEND_ZERO;
    blendDesc.DestBlendAlpha = D3D10_BLEND_ONE;
    blendDesc.BlendOpAlpha = D3D10_BLEND_OP_ADD;
    blendDesc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D10BlendState> additive;
    D3D10_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D10_FILL_SOLID;
    rasterDesc.CullMode = D3D10_CULL_NONE;
    rasterDesc.DepthClipEnable = TRUE;
    ComPtr<ID3D10RasterizerState> raster;
    const D3D10_INPUT_ELEMENT_DESC element{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
    if (FAILED(device->CreateTexture2D(&spriteDesc, &spriteData, &spriteTexture)) ||
        FAILED(device->CreateShaderResourceView(spriteTexture.Get(), nullptr, &spriteView)) ||
        FAILED(device->CreateBuffer(&vbDesc, &vbData, &vb)) || FAILED(device->CreateBlendState(&blendDesc, &additive)) ||
        FAILED(device->CreateRasterizerState(&rasterDesc, &raster)))
        return 1;

    const auto render = [&](const char* level, float jitterPixels) -> std::vector<float> {
        ComPtr<ID3DBlob> vertexCode, pixelCode, errors;
        const D3D_SHADER_MACRO vertexMacros[]{{"STARS", level}, {"VERTEX", "1"}, {}}, pixelMacros[]{{"STARS", level}, {}};
        const char* source = graphics::sources::kStars;
        if (FAILED(D3DCompile(source, std::strlen(source), "Stars", vertexMacros, nullptr, "VertexMain", "vs_4_0", 0, 0,
                &vertexCode, &errors)) ||
            FAILED(D3DCompile(source, std::strlen(source), "Stars", pixelMacros, nullptr, "PixelMain", "ps_4_0", 0, 0,
                &pixelCode, &errors)))
        {
            std::printf("  Stars: %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "no compiler");
            return {};
        }
        ComPtr<ID3D10VertexShader> vertex;
        ComPtr<ID3D10PixelShader> pixel;
        ComPtr<ID3D10InputLayout> layout;
        device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &vertex);
        device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), &pixel);
        device->CreateInputLayout(&element, 1, vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &layout);
        const D3D10_TEXTURE2D_DESC targetDesc{width, height, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0},
            D3D10_USAGE_DEFAULT, D3D10_BIND_RENDER_TARGET, 0, 0};
        ComPtr<ID3D10Texture2D> target;
        ComPtr<ID3D10RenderTargetView> targetView;
        device->CreateTexture2D(&targetDesc, nullptr, &target);
        device->CreateRenderTargetView(target.Get(), nullptr, &targetView);
        const float night[4]{0.004f, 0.007f, 0.018f, 1.0f};
        device->ClearRenderTargetView(targetView.Get(), night);
        ID3D10RenderTargetView* targets = targetView.Get();
        device->OMSetRenderTargets(1, &targets, nullptr);
        const float factor[4]{};
        device->OMSetBlendState(additive.Get(), factor, ~0u);
        device->RSSetState(raster.Get());
        const D3D10_VIEWPORT viewport{0, 0, width, height, 0.0f, 1.0f};
        device->RSSetViewports(1, &viewport);
        device->IASetInputLayout(layout.Get());
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D10Buffer* buffer = vb.Get();
        const UINT stride = 16, offset = 0;
        device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
        auto starGlobals = Constants(quad(jitterPixels * 2.0f / width));
        auto pixelGlobals = Constants({0, 0, 0, 1.0f});
        auto screen = Constants({2.0f / width, 2.0f / height, 0.0f, height / 1080.0f});
        ID3D10Buffer* vertexBuffers[2]{starGlobals.Get(), nullptr};
        device->VSSetConstantBuffers(1, 1, &vertexBuffers[0]);
        ID3D10Buffer* screenBuffer = screen.Get();
        device->VSSetConstantBuffers(5, 1, &screenBuffer);
        ID3D10Buffer* pixelBuffer = pixelGlobals.Get();
        device->PSSetConstantBuffers(1, 1, &pixelBuffer);
        ID3D10ShaderResourceView* view = spriteView.Get();
        device->PSSetShaderResources(0, 1, &view);
        ID3D10SamplerState* sampler = clamp.Get();
        device->PSSetSamplers(0, 1, &sampler);
        device->VSSetShader(vertex.Get());
        device->GSSetShader(nullptr);
        device->PSSetShader(pixel.Get());
        device->Draw(static_cast<UINT>(vertices.size() / 4), 0);
        device->OMSetBlendState(nullptr, factor, ~0u);
        return Read(target.Get());
    };
    const auto before = render("0", 0.0f), after = render("1", 0.0f), shifted = render("1", 0.5f);
    if (before.empty() || after.empty() || shifted.empty())
        return 1;
    // Total light above the sky, for the jitter check.
    const auto total = [&](const std::vector<float>& image) {
        double sum = 0.0;
        for (size_t i = 0; i < image.size(); i += 4)
            sum += std::max(image[i] + image[i + 1] + image[i + 2] - 0.029f, 0.0f);
        return sum;
    };
    // Per star in view: the peak near its projected centre, and its footprint, the pixels above a quarter of the peak.
    std::vector<float> peaks, footprints[2];
    for (UINT i = 0; i < kStars; ++i)
    {
        const Float3 p{vertices[i * 24], vertices[i * 24 + 1], vertices[i * 24 + 2]};
        const float w = Dot(p, forward);
        if (w <= 0.0f)
            continue;
        const float x = (Dot(p, right) / tanX / w * 0.5f + 0.5f) * width, y = (0.5f - Dot(p, up) / tanY / w * 0.5f) * height;
        if (x < 4 || y < 4 || x > width - 5 || y > height - 5)
            continue;
        for (int k = 0; k < 2; ++k)
        {
            const auto& image = k ? after : before;
            const auto light = [&](int dx, int dy) {
                const size_t at = (static_cast<size_t>(y + dy) * width + static_cast<size_t>(x + dx)) * 4;
                return image[at] + image[at + 1] + image[at + 2] - 0.029f;
            };
            float peak = 0.0f;
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx)
                    peak = std::max(peak, light(dx, dy));
            int footprint = 0;
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx)
                    footprint += light(dx, dy) > peak * 0.25f;
            footprints[k].push_back(static_cast<float>(footprint));
            if (k)
                peaks.push_back(peak);
        }
    }
    if (peaks.empty())
        return 1;
    for (auto& values : footprints)
        std::sort(values.begin(), values.end());
    std::sort(peaks.begin(), peaks.end());
    const float median = peaks[peaks.size() / 2], top = peaks[peaks.size() * 99 / 100];
    const float stockSize = footprints[0][footprints[0].size() / 2], pointSize = footprints[1][footprints[1].size() / 2];
    const double totalAfter = total(after), change = totalAfter > 0.0 ? std::fabs(total(shifted) - totalAfter) / totalAfter : 1.0;
    std::printf("  Stars: %zu in view; median star covers %.0f pixels stock and %.0f as points; brightest 1%% %.2f against "
        "median %.2f; half-pixel jitter changes total light by %.2f%%.\n", peaks.size(), stockSize, pointSize, top, median,
        change * 100.0);
    if (folder)
    {
        std::vector<float> crops[2];
        for (int k = 0; k < 2; ++k)
        {
            const auto& source = k ? after : before;
            crops[k].resize(kWidth * kHeight * 4);
            // The pair shows the middle 960x540 of each image at full resolution.
            for (UINT y = 0; y < kHeight; ++y)
                std::copy_n(&source[((static_cast<size_t>(y) + height / 4) * width + width / 4) * 4], kWidth * 4,
                    &crops[k][static_cast<size_t>(y) * kWidth * 4]);
        }
        WritePair(std::string(folder) + "/stars-night.bmp", crops[0], crops[1], kWidth / 4, kHeight / 4);
    }
    return pointSize <= 5.0f && stockSize >= 12.0f && top >= median * 4.0f && change <= 0.05 ? 0 : 1;
}

int main(int argc, char** argv)
{
    const char* folder = argc > 1 ? argv[1] : nullptr;
    if (FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_FEATURE_LEVEL_10_0,
            D3D10_1_SDK_VERSION, &device)))
        return 2;
    D3D10_SAMPLER_DESC sampler{};
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D10_TEXTURE_ADDRESS_WRAP;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    device->CreateSamplerState(&sampler, &wrap);
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    device->CreateSamplerState(&sampler, &clamp);
    if (!CreatePipeline())
        return 3;
    // The Base pack the build generates, or the pack folder given after the output folder.
    const std::filesystem::path base = WATER_TEXTURES_BASE;
    const std::filesystem::path chosen = argc > 2 ? std::filesystem::path(argv[2]) : base;
    waterPack = std::make_unique<graphics::water::TextureSet>();
    if (!waterPack->Load(device.Get(), [&](const wchar_t* file) { return chosen / file; }, base, &ShowcaseLog))
        return 4;
    std::printf("  Water textures from %s.\n", chosen.string().c_str());
    if (!InstallGameWater(chosen))
        return 5;
    // SHOWCASE_ONLY=grass renders the distant grass shots alone.
    char only[16]{};
    GetEnvironmentVariableA("SHOWCASE_ONLY", only, sizeof(only));
    if (!std::strcmp(only, "shore"))
    {
        if (!BakePanau()) return 1;
        int failures = CoastalGrid(folder);
        failures += FoamAtWaterline(folder);
        failures += OffshoreTaller();
        return failures;
    }
    if (!std::strcmp(only, "grass"))
        return RenderDistantGrass(folder) ? 1 : 0;
    if (!std::strcmp(only, "lights"))
        return RenderDistantLights(folder) ? 1 : 0;
    if (!std::strcmp(only, "traffic"))
        return RenderFarTraffic(folder) ? 1 : 0;
    if (!std::strcmp(only, "under"))
        return RenderUnderwaterUp(folder) ? 1 : 0;
    if (!std::strcmp(only, "night"))
        return RenderNightClouds(folder) ? 1 : 0;
    if (!std::strcmp(only, "stars"))
        return RenderStars(folder);
    if (!std::strcmp(only, "wet"))
        return RenderWetGround(folder) ? 1 : 0;
    if (!std::strcmp(only, "rain"))
        return RainDirection(folder) + Turn(RainOnBeach(), folder) ? 1 : 0;
    if (!std::strcmp(only, "aa"))
        return RenderAntiAliasing(folder) + RenderTemporal(folder) ? 1 : 0;
    if (!std::strcmp(only, "clear"))
        return RenderOvercastDistance() + RenderClearDistance(ClearCoast(), folder) + RenderClearDistance(Waterfront(), folder) ? 1 : 0;
    if (!std::strcmp(only, "bright"))
    {
        int dark = 0;
        for (const auto& setting : {StormHills(), Dusk(), JungleNoon()})
            dark += RenderBrightness(setting, folder);
        return dark + RenderLevels(folder) ? 1 : 0;
    }
    int failures = 0;
    failures += OffshoreTaller();
    failures += FoamAtWaterline(folder);
    failures += RiverCalm();
    failures += EstuaryWalk(folder);
    for (const auto& setting : {RiverDusk(), RiverNight()})
        failures += RenderGameWater(setting, folder);
    for (const auto& setting : {Calm(), Storm(), River(), Rain(), Shallows()})
        failures += RenderWater(setting, folder);
    for (const auto& setting : {RainOnBeach(), RainAtNight(), SnowOnHills(), Sandstorm()})
        failures += RenderPrecipitation(setting, folder);
    failures += RainDirection(folder);
    for (const auto& setting : {StormHills(), Dusk(), Desert(), DesertSandstorm(), JungleNoon()})
        failures += RenderLook(setting, folder);
    for (const auto& setting : {StormHills(), Dusk(), JungleNoon()})
        failures += RenderBrightness(setting, folder);
    failures += RenderLevels(folder);
    failures += RenderAntiAliasing(folder);
    failures += RenderTemporal(folder);
    failures += RenderClearDistance(ClearCoast(), folder) + RenderClearDistance(Waterfront(), folder);
    failures += RenderOvercastDistance();
    failures += RenderFlash(folder);
    failures += Turn(RainOnBeach(), folder) + Turn(Sandstorm(), folder);
    failures += RenderPanau(folder);
    failures += RenderDistantGrass(folder);
    failures += RenderDistantLights(folder);
    failures += RenderFarTraffic(folder);
    failures += RenderUnderwaterUp(folder);
    failures += RenderNightClouds(folder);
    failures += RenderWetGround(folder);
    failures += RenderStars(folder);
    std::printf(failures ? "Showcase failed.\n" : "Water and precipitation behave.\n");
    waterPack.reset();
    return failures ? 1 : 0;
}
