#include <filesystem>
#include <array>
// Proves the HLSL translations in ShaderSources.h match the game's own shaders. Each pair runs on WARP over thousands
// of random inputs and the outputs are compared. The stock bytecode is read from the installed game's shader bundle.
#include "../src/ShaderSources.h"
#include "../src/Ocean.cpp"
#include "../src/WaterMap.cpp"
#include "../src/WaterTextures.cpp"
#include "../src/Wake.h"
#include <Windows.h>
#include <d3d10_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kSide = 64, kPoints = kSide * kSide;

std::vector<std::uint8_t> bundle;
ComPtr<ID3D10Device1> device;
std::mt19937 random{1234};

float Uniform(float low, float high)
{
    return std::uniform_real_distribution<float>(low, high)(random);
}

/// <summary>Returns the shader blob in the bundle whose DXBC checksum starts with the hex text.</summary>
std::vector<std::uint8_t> Stock(const char* checksum)
{
    std::uint8_t want[16]{};
    for (int i = 0; i < 16; ++i)
        want[i] = static_cast<std::uint8_t>(std::stoul(std::string(checksum + i * 2, 2), nullptr, 16));
    for (size_t i = 0; i + 32 < bundle.size(); ++i)
    {
        if (std::memcmp(&bundle[i], "DXBC", 4) != 0 || std::memcmp(&bundle[i + 4], want, 16) != 0)
            continue;
        std::uint32_t size{};
        std::memcpy(&size, &bundle[i + 24], 4);
        if (i + size <= bundle.size())
            return {bundle.begin() + i, bundle.begin() + i + size};
    }
    return {};
}

ComPtr<ID3DBlob> Compile(const char* source, const char* entry, const char* profile,
                         std::initializer_list<D3D_SHADER_MACRO> macros)
{
    std::vector<D3D_SHADER_MACRO> list(macros);
    list.push_back({nullptr, nullptr});
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "Parity", list.data(), nullptr, entry, profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        std::printf("  %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed");
        return nullptr;
    }
    return code;
}

ComPtr<ID3D10Buffer> Constants(const std::vector<float>& values)
{
    std::vector<float> padded(values);
    padded.resize((padded.size() + 3) / 4 * 4 + 4);
    const D3D10_BUFFER_DESC desc{static_cast<UINT>(padded.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_CONSTANT_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{padded.data(), 0, 0};
    ComPtr<ID3D10Buffer> buffer;
    device->CreateBuffer(&desc, &data, &buffer);
    return buffer;
}

/// <summary>Captured values jittered by up to 20%, with small noise on zeros.</summary>
std::vector<float> Jitter(std::vector<float> values)
{
    for (auto& value : values)
        value = value == 0.0f ? Uniform(-0.01f, 0.01f) : value * Uniform(0.8f, 1.2f);
    return values;
}

ComPtr<ID3D10ShaderResourceView> RandomTexture(float low, float high)
{
    std::vector<std::uint16_t> texels(64 * 64 * 4);
    for (auto& texel : texels)
    {
        // Half floats from a float in range.
        const float value = Uniform(low, high);
        std::uint32_t bits;
        std::memcpy(&bits, &value, 4);
        const std::uint32_t sign = (bits >> 16) & 0x8000, exponent = (bits >> 23) & 0xFF, mantissa = bits & 0x7FFFFF;
        texel = static_cast<std::uint16_t>(exponent < 113 ? sign : sign | ((exponent - 112) << 10) | (mantissa >> 13));
    }
    const D3D10_TEXTURE2D_DESC desc{64, 64, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{texels.data(), 64 * 8, 0};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> view;
    device->CreateTexture2D(&desc, &data, &texture);
    device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

std::vector<float> Read(ID3D10Resource* resource, bool texture, UINT bytes)
{
    ComPtr<ID3D10Resource> staging;
    if (texture)
    {
        D3D10_TEXTURE2D_DESC desc{};
        static_cast<ID3D10Texture2D*>(resource)->GetDesc(&desc);
        desc.Usage = D3D10_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
        ComPtr<ID3D10Texture2D> copy;
        device->CreateTexture2D(&desc, nullptr, &copy);
        staging = copy;
    }
    else
    {
        const D3D10_BUFFER_DESC desc{bytes, D3D10_USAGE_STAGING, 0, D3D10_CPU_ACCESS_READ, 0};
        ComPtr<ID3D10Buffer> copy;
        device->CreateBuffer(&desc, nullptr, &copy);
        staging = copy;
    }
    device->CopyResource(staging.Get(), resource);
    std::vector<float> values(bytes / 4);
    if (texture)
    {
        D3D10_MAPPED_TEXTURE2D mapped{};
        auto* copy = static_cast<ID3D10Texture2D*>(staging.Get());
        if (SUCCEEDED(copy->Map(0, D3D10_MAP_READ, 0, &mapped)))
        {
            for (UINT y = 0; y < kSide; ++y)
                std::memcpy(&values[y * kSide * 4], static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch,
                    kSide * 16);
            copy->Unmap(0);
        }
    }
    else
    {
        void* data{};
        auto* copy = static_cast<ID3D10Buffer*>(staging.Get());
        if (SUCCEEDED(copy->Map(D3D10_MAP_READ, 0, &data)))
        {
            std::memcpy(values.data(), data, bytes);
            copy->Unmap();
        }
    }
    return values;
}

/// <summary>Counts values that differ by more than a relative tolerance. Both NaN counts as equal.</summary>
int Compare(const char* name, const std::vector<float>& stock, const std::vector<float>& ours)
{
    int bad = 0;
    double worst = 0.0;
    size_t finite = 0;
    for (size_t i = 0; i < stock.size(); ++i)
    {
        const float a = stock[i], b = ours[i];
        if (std::isnan(a) && std::isnan(b))
            continue;
        if (std::isinf(a) && a == b)
            continue;
        finite += std::isfinite(a);
        const double error = std::fabs(static_cast<double>(a) - b) / std::max({1.0, std::fabs(static_cast<double>(a)),
            std::fabs(static_cast<double>(b))});
        worst = std::max(worst, std::isnan(error) ? 1e9 : error);
        bad += !(error <= 2e-3);
    }
    std::printf("  %s: %zu values, %zu finite, %d differ, worst relative error %.2g.\n", name, stock.size(), finite, bad,
        worst);
    return finite < stock.size() / 2 ? 1 : bad;
}

struct Range
{
    float low, high;
};

/// <summary>One interpolant: semantic index and component ranges.</summary>
struct Attribute
{
    const char* semantic;
    UINT index;
    float low[4], high[4];
};

/// <summary>Draws one point per pixel with random interpolants through both pixel shaders and compares the targets.</summary>
int PixelParity(const char* name, const std::vector<std::uint8_t>& stock, ID3DBlob* ours,
                const std::vector<Attribute>& attributes, UINT targets,
                const std::vector<std::pair<UINT, ComPtr<ID3D10Buffer>>>& constants,
                const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>>& textures)
{
    if (stock.empty() || !ours)
    {
        std::printf("  %s: missing shader.\n", name);
        return 1;
    }
    std::string source = "struct Point { float4 position : SV_Position;";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += " float4 a" + std::to_string(i) + " : " + attributes[i].semantic + std::to_string(attributes[i].index) + ";";
    source += " };\nPoint main(float2 pixel : PIXEL";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += ", float4 a" + std::to_string(i) + " : A" + std::to_string(i);
    source += ")\n{\n    Point p;\n    p.position = float4((pixel + 0.5) / " + std::to_string(kSide) +
        ".0 * float2(2, -2) + float2(-1, 1), 0.5, 1.0);\n";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += "    p.a" + std::to_string(i) + " = a" + std::to_string(i) + ";\n";
    source += "    return p;\n}\n";
    const auto vertexCode = Compile(source.c_str(), "main", "vs_4_0", {});
    std::vector<D3D10_INPUT_ELEMENT_DESC> elements{{"PIXEL", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}};

    for (size_t i = 0; i < attributes.size(); ++i)
        elements.push_back({"A", static_cast<UINT>(i), DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(8 + i * 16),
            D3D10_INPUT_PER_VERTEX_DATA, 0});

    const UINT stride = static_cast<UINT>(8 + attributes.size() * 16);
    std::vector<float> points(kPoints * stride / 4);
    for (UINT p = 0; p < kPoints; ++p)
    {
        float* v = &points[p * stride / 4];
        v[0] = static_cast<float>(p % kSide);
        v[1] = static_cast<float>(p / kSide);
        for (size_t i = 0; i < attributes.size(); ++i)
            for (int c = 0; c < 4; ++c)
                v[2 + i * 4 + c] = Uniform(attributes[i].low[c], attributes[i].high[c]);
    }
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(points.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{points.data(), 0, 0};
    ComPtr<ID3D10Buffer> vertices;
    ComPtr<ID3D10InputLayout> layout;
    ComPtr<ID3D10VertexShader> vertex;
    ComPtr<ID3D10PixelShader> pixels[2];
    if (!vertexCode || FAILED(device->CreateBuffer(&vbDesc, &vbData, &vertices)) ||
        FAILED(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), vertexCode->GetBufferPointer(),
            vertexCode->GetBufferSize(), &layout)) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &vertex)) ||
        FAILED(device->CreatePixelShader(stock.data(), stock.size(), &pixels[0])) ||
        FAILED(device->CreatePixelShader(ours->GetBufferPointer(), ours->GetBufferSize(), &pixels[1])))
    {
        std::printf("  %s: could not create the shaders.\n", name);
        return 1;
    }
    std::vector<float> results[2];
    for (int run = 0; run < 2; ++run)
    {
        ComPtr<ID3D10Texture2D> textureTargets[2];
        ComPtr<ID3D10RenderTargetView> views[2];
        for (UINT t = 0; t < targets; ++t)
        {
            const D3D10_TEXTURE2D_DESC desc{kSide, kSide, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
                D3D10_BIND_RENDER_TARGET, 0, 0};
            device->CreateTexture2D(&desc, nullptr, &textureTargets[t]);
            device->CreateRenderTargetView(textureTargets[t].Get(), nullptr, &views[t]);
            const float clear[4]{-7.0f, -7.0f, -7.0f, -7.0f};
            device->ClearRenderTargetView(views[t].Get(), clear);
        }
        ID3D10RenderTargetView* bound[2]{views[0].Get(), views[1].Get()};
        device->OMSetRenderTargets(targets, bound, nullptr);
        const D3D10_VIEWPORT viewport{0, 0, kSide, kSide, 0.0f, 1.0f};
        device->RSSetViewports(1, &viewport);
        device->IASetInputLayout(layout.Get());
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
        ID3D10Buffer* vb = vertices.Get();
        const UINT offset = 0;
        device->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        device->VSSetShader(vertex.Get());
        device->PSSetShader(pixels[run].Get());
        for (const auto& [slot, buffer] : constants)
        {
            ID3D10Buffer* b = buffer.Get();
            device->PSSetConstantBuffers(slot, 1, &b);
        }
        for (const auto& [slot, view] : textures)
        {
            ID3D10ShaderResourceView* v = view.Get();
            device->PSSetShaderResources(slot, 1, &v);
        }
        device->Draw(kPoints, 0);
        for (UINT t = 0; t < targets; ++t)
        {
            auto values = Read(textureTargets[t].Get(), true, kPoints * 16);
            results[run].insert(results[run].end(), values.begin(), values.end());
        }
    }
    return Compare(name, results[0], results[1]);
}

/// <summary>Runs random vertices through both vertex shaders with stream output and compares every output.</summary>
int VertexParity(const char* name, const std::vector<std::uint8_t>& stock, ID3DBlob* ours,
                 const std::vector<D3D10_INPUT_ELEMENT_DESC>& elements, const std::vector<Range>& ranges,
                 const std::vector<D3D10_SO_DECLARATION_ENTRY>& outputs, UINT outputStride,
                 const std::vector<std::pair<UINT, ComPtr<ID3D10Buffer>>>& constants,
                 const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>>& textures = {})
{
    if (stock.empty() || !ours)
    {
        std::printf("  %s: missing shader.\n", name);
        return 1;
    }
    UINT stride = 0;
    for (const auto& element : elements)
        stride = std::max(stride, element.AlignedByteOffset + 16);
    std::vector<float> vertices(kPoints * stride / 4);
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        const auto& range = ranges[i % ranges.size()];
        vertices[i] = Uniform(range.low, range.high);
    }
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(vertices.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{vertices.data(), 0, 0};
    ComPtr<ID3D10Buffer> vb;
    device->CreateBuffer(&vbDesc, &vbData, &vb);
    std::vector<float> results[2];
    for (int run = 0; run < 2; ++run)
    {
        const void* code = run ? ours->GetBufferPointer() : static_cast<const void*>(stock.data());
        const SIZE_T size = run ? ours->GetBufferSize() : stock.size();
        ComPtr<ID3D10VertexShader> vertex;
        ComPtr<ID3D10GeometryShader> streamOut;
        ComPtr<ID3D10InputLayout> layout;
        const D3D10_BUFFER_DESC soDesc{kPoints * outputStride, D3D10_USAGE_DEFAULT, D3D10_BIND_STREAM_OUTPUT, 0, 0};
        ComPtr<ID3D10Buffer> so;
        if (FAILED(device->CreateVertexShader(code, size, &vertex)) ||
            FAILED(device->CreateGeometryShaderWithStreamOutput(code, size, outputs.data(), static_cast<UINT>(outputs.size()),
                outputStride, &streamOut)) ||
            FAILED(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), code, size, &layout)) ||
            FAILED(device->CreateBuffer(&soDesc, nullptr, &so)))
        {
            std::printf("  %s: could not create the stream output.\n", name);
            return 1;
        }
        device->IASetInputLayout(layout.Get());
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
        ID3D10Buffer* input = vb.Get();
        const UINT offset = 0;
        device->IASetVertexBuffers(0, 1, &input, &stride, &offset);
        device->VSSetShader(vertex.Get());
        device->GSSetShader(streamOut.Get());
        device->PSSetShader(nullptr);
        ID3D10Buffer* target = so.Get();
        device->SOSetTargets(1, &target, &offset);
        for (const auto& [slot, buffer] : constants)
        {
            ID3D10Buffer* b = buffer.Get();
            device->VSSetConstantBuffers(slot, 1, &b);
        }
        for (const auto& [slot, srv] : textures)
        {
            ID3D10ShaderResourceView* v = srv.Get();
            device->VSSetShaderResources(slot, 1, &v);
        }
        device->Draw(kPoints, 0);
        ID3D10Buffer* none{};
        device->SOSetTargets(1, &none, &offset);
        device->GSSetShader(nullptr);
        results[run] = Read(so.Get(), false, kPoints * outputStride);
    }
    return Compare(name, results[0], results[1]);
}

/// <summary>Shades one point per input through a pixel shader and returns the first target's RGBA per point.</summary>
/// <remarks>inputs holds four floats per attribute per point, at most kPoints points.</remarks>
std::vector<float> Shade(ID3DBlob* pixel, const std::vector<Attribute>& attributes, const std::vector<float>& inputs,
                         const std::vector<std::pair<UINT, ComPtr<ID3D10Buffer>>>& constants,
                         const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>>& textures)
{
    const size_t perPoint = attributes.size() * 4, count = inputs.size() / perPoint;
    std::string source = "struct Point { float4 position : SV_Position;";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += " float4 a" + std::to_string(i) + " : " + attributes[i].semantic + std::to_string(attributes[i].index) + ";";
    source += " };\nPoint main(float2 pixel : PIXEL";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += ", float4 a" + std::to_string(i) + " : A" + std::to_string(i);
    source += ")\n{\n    Point p;\n    p.position = float4((pixel + 0.5) / " + std::to_string(kSide) +
        ".0 * float2(2, -2) + float2(-1, 1), 0.5, 1.0);\n";
    for (size_t i = 0; i < attributes.size(); ++i)
        source += "    p.a" + std::to_string(i) + " = a" + std::to_string(i) + ";\n";
    source += "    return p;\n}\n";
    const auto vertexCode = Compile(source.c_str(), "main", "vs_4_0", {});
    std::vector<D3D10_INPUT_ELEMENT_DESC> elements{{"PIXEL", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    for (size_t i = 0; i < attributes.size(); ++i)
        elements.push_back({"A", static_cast<UINT>(i), DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(8 + i * 16),
            D3D10_INPUT_PER_VERTEX_DATA, 0});
    const UINT stride = static_cast<UINT>(8 + perPoint * 4);
    std::vector<float> points(count * stride / 4);
    for (size_t p = 0; p < count; ++p)
    {
        float* v = &points[p * stride / 4];
        v[0] = static_cast<float>(p % kSide);
        v[1] = static_cast<float>(p / kSide);
        std::memcpy(v + 2, &inputs[p * perPoint], perPoint * 4);
    }
    const D3D10_BUFFER_DESC vbDesc{static_cast<UINT>(points.size() * 4), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA vbData{points.data(), 0, 0};
    ComPtr<ID3D10Buffer> vertices;
    ComPtr<ID3D10InputLayout> layout;
    ComPtr<ID3D10VertexShader> vertex;
    ComPtr<ID3D10PixelShader> shader;
    const D3D10_TEXTURE2D_DESC desc{kSide, kSide, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D10Texture2D> target;
    ComPtr<ID3D10RenderTargetView> view;
    if (!vertexCode || !pixel || count > kPoints || FAILED(device->CreateBuffer(&vbDesc, &vbData, &vertices)) ||
        FAILED(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), vertexCode->GetBufferPointer(),
            vertexCode->GetBufferSize(), &layout)) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &vertex)) ||
        FAILED(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), &shader)) ||
        FAILED(device->CreateTexture2D(&desc, nullptr, &target)) ||
        FAILED(device->CreateRenderTargetView(target.Get(), nullptr, &view)))
        return {};
    ID3D10RenderTargetView* bound = view.Get();
    device->OMSetRenderTargets(1, &bound, nullptr);
    const D3D10_VIEWPORT viewport{0, 0, kSide, kSide, 0.0f, 1.0f};
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(layout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D10Buffer* vb = vertices.Get();
    const UINT offset = 0;
    device->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    device->VSSetShader(vertex.Get());
    device->PSSetShader(shader.Get());
    for (const auto& [slot, buffer] : constants)
    {
        ID3D10Buffer* b = buffer.Get();
        device->PSSetConstantBuffers(slot, 1, &b);
    }
    for (const auto& [slot, srv] : textures)
    {
        ID3D10ShaderResourceView* v = srv.Get();
        device->PSSetShaderResources(slot, 1, &v);
    }
    device->Draw(static_cast<UINT>(count), 0);
    auto values = Read(target.Get(), true, kPoints * 16);
    values.resize(count * 4);
    return values;
}

ComPtr<ID3D10ShaderResourceView> ConstantTexture(float r, float g, float b)
{
    random.seed(1);
    auto view = RandomTexture(0.0f, 0.0f);
    ComPtr<ID3D10Resource> resource;
    view->GetResource(&resource);
    std::vector<float> texels(64 * 64 * 4);
    for (size_t i = 0; i < texels.size(); i += 4)
        texels[i] = r, texels[i + 1] = g, texels[i + 2] = b, texels[i + 3] = 1.0f;
    const D3D10_TEXTURE2D_DESC desc{64, 64, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{texels.data(), 64 * 16, 0};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> result;
    device->CreateTexture2D(&desc, &data, &texture);
    device->CreateShaderResourceView(texture.Get(), nullptr, &result);
    return result;
}

// The enhanced sky keeps the stock colour at and below the horizon, where the distance fog meets it, for a camera at
// sea level, 500 m and 2,000 m. Above it the colour changes without a step away from the sun and stays under the
// highlight cap.
int SkyHorizon(const char* level)
{
    const auto sky = Compile(graphics::sources::kSky, "PixelMain", "ps_4_0", {{"SKY", level}});
    const float stock[3] = {0.55f, 0.66f, 0.8f};
    const auto gradient = ConstantTexture(stock[0], stock[1], stock[2]);
    constexpr int kSteps = 240;
    constexpr float kLow = -0.15f, kStep = 0.0025f;
    int failures = 0;
    for (float sunElevation : {0.03f, 0.25f, 1.2f})
    {
        const float sun[3] = {0.0f, std::sin(sunElevation), std::cos(sunElevation)};
        for (float azimuth : {0.0f, 0.6f, 1.57f, 3.14f})
        {
            std::vector<float> inputs;
            for (int i = 0; i < kSteps; ++i)
            {
                const float e = kLow + kStep * i;
                inputs.insert(inputs.end(), {0.5f, 0.5f, 0.5f, 0.5f, std::cos(e) * std::sin(azimuth), std::sin(e),
                    std::cos(e) * std::cos(azimuth), 0.0f});
            }
            const auto out = Shade(sky.Get(), {{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}}, inputs,
                {{1, Constants({0.5f, 0, 0, 0})}, {5, Constants({sun[0], sun[1], sun[2], 1.0f, 1.3f, 0, 0, 0, 0, 0, 0, 0})}},
                {{0, gradient}});
            if (out.size() != kSteps * 4)
                return 1;
            float worstStep = 0.0f, worstHorizon = 0.0f, brightest = 0.0f;
            for (int i = 0; i < kSteps; ++i)
                for (int c = 0; c < 3; ++c)
                {
                    const float value = out[i * 4 + c];
                    brightest = std::max(brightest, value);
                    if (kLow + kStep * i <= 0.0f)
                        worstHorizon = std::max(worstHorizon, std::fabs(value - stock[c]));
                    // The glow around the sun may rise steeply.
                    const float e = kLow + kStep * i;
                    const float toSun = std::cos(e) * std::cos(azimuth) * sun[2] + std::sin(e) * sun[1];
                    if (i > 0 && toSun < std::cos(0.15f))
                        worstStep = std::max(worstStep, std::fabs(value - out[(i - 1) * 4 + c]));
                }
            // The sea horizon dips below level by acos(R / (R + h)).
            for (float height : {0.0f, 500.0f, 2000.0f})
            {
                const float dip = std::acos(6371e3f / (6371e3f + height));
                const int at = static_cast<int>((-dip - kLow) / kStep);
                for (int c = 0; c < 3; ++c)
                    worstHorizon = std::max(worstHorizon, std::fabs(out[at * 4 + c] - stock[c]));
            }
            const bool bad = worstHorizon > 2e-3f || worstStep > 0.03f || brightest > 0.851f;
            if (bad)
                std::printf("  Sky %s, sun at %.2f, azimuth %.2f: horizon off by %.4f, largest step %.4f, brightest %.3f.\n",
                    level, sunElevation, azimuth, worstHorizon, worstStep, brightest);
            failures += bad;
        }
    }
    std::printf("  Sky %s horizon: %s.\n", level, failures ? "steps or a bright band" : "smooth at every height");
    return failures;
}

// A dusty fog colour at full weight turns the whole enhanced dome dusty, below and above the horizon.
int SkyTint(const char* level)
{
    const auto sky = Compile(graphics::sources::kSky, "PixelMain", "ps_4_0", {{"SKY", level}});
    const auto gradient = ConstantTexture(0.55f, 0.66f, 0.8f);
    std::vector<float> inputs;
    for (int i = 0; i < 64; ++i)
    {
        const float e = -0.1f + 0.025f * i;
        inputs.insert(inputs.end(), {0.5f, 0.5f, 0.5f, 0.5f, 0.0f, std::sin(e), std::cos(e), 0.0f});
    }
    const auto out = Shade(sky.Get(), {{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}}, inputs,
        {{1, Constants({0.5f, 0, 0, 0})}, {5, Constants({0, 0.5f, 0.87f, 1.0f, 1.0f, 0, 0, 0, 0.8f, 0.55f, 0.3f, 1.0f})}},
        {{0, gradient}});
    int blue = out.empty() ? 1 : 0;
    for (size_t i = 0; i + 3 < out.size(); i += 4)
        blue += out[i] <= out[i + 2];
    std::printf("  Sky %s with a dusty fog colour: %d of 64 directions stay blue.\n", level, blue);
    return blue ? 1 : 0;
}

std::vector<float> Floats(std::initializer_list<float> values)
{
    return values;
}

/// <summary>Sea constants for a wind speed and rain intensity at time seconds, as floats.</summary>
std::vector<float> SeaConstants(float wind, float rain, double time = 100.0)
{
    graphics::ocean::Sea sea;
    sea.Update(time, {wind, {0.8f, 0.6f}, rain, 0.0f});
    graphics::ocean::Constants constants;
    sea.Fill(constants);
    const auto* values = reinterpret_cast<const float*>(&constants);
    return std::vector<float>(values, values + sizeof(constants) / sizeof(float));
}

// Enhanced water inputs for a point: uv, view (camera minus point, z up), foam uv (world x and z), blend, halfway,
// projected, river and rest. The camera is 10 m up and 30 m back.
std::vector<float> WaterPoint(float x, float z, float depth, bool standard)
{
    if (standard)
        return {x, z, 0, 1, 250, 250, 300, 0, 0.3f, 0, 0, 0, 0, 0.6f, 0.8f, 0, 0, 0, 0, 30,
            -x, -30.0f - z, 10, 0, 0, 0, 0, depth, x, z, 0, 0};
    return {x * 0.025f, z * 0.025f, 0, 0, -x, -30.0f - z, 10, 0, x, z, 0, 0, 0.3f, 0, 0, 0, 0, 0.6f, 0.8f, 30, 250, 250,
        300, 0, 0, 0, 0, depth, x, z, 0, 0};
}

const std::vector<Attribute> kWaterAttributes{{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}, {"TEXCOORD", 2, {}, {}},
    {"TEXCOORD", 3, {}, {}}, {"TEXCOORD", 4, {}, {}}, {"TEXCOORD", 5, {}, {}}, {"TEXCOORD", 6, {}, {}},
    {"TEXCOORD", 7, {}, {}}};
// Enhanced water over a sea bed 1 m down is greener than over one 13 m down, which is deep blue.
int WaterDepthColour(const std::vector<float>& globals, const std::vector<float>& material, ID3DBlob* water,
                     const ComPtr<ID3D10Buffer>& waves)
{
    const auto shade = [&](float bed) {
        // material[1] maps hardware depth d to 1 / (2 d + 2e-5). The surface is 30 m away and the camera 10 m up, so
        // the bed sits a third of the extra distance below the surface.
        const float raw = (1.0f / (30.0f + bed * 3.0f) - 2e-5f) / 2.0f;
        std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{{1u, ConstantTexture(0.3f, 0.35f, 0.4f)},
            {2u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {5u, ConstantTexture(0.6f, 0.55f, 0.4f)},
            {6u, ConstantTexture(0.0f, 0.0f, 0.0f)}, {7u, ConstantTexture(raw, raw, raw)},
            {9u, ConstantTexture(0.0f, 0.0f, 0.0f)}, {10u, ConstantTexture(0.0f, 0.0f, 0.0f)},
            {11u, ConstantTexture(0.0f, 0.0f, 0.0f)}};
        const auto out = Shade(water, kWaterAttributes, WaterPoint(0.0f, 0.0f, bed, !waves),
            {{0, Constants(globals)}, {1, Constants(material)}, {2, waves}, {6, Constants(SeaConstants(4.0f, 0.0f))}},
            textures);
        return out.size() >= 3 ? std::array<float, 3>{out[0], out[1], out[2]} : std::array<float, 3>{};
    };
    const auto shallow = shade(1.0f), deep = shade(13.0f);
    std::printf("  Water colour over a 1 m bed %.3f %.3f %.3f, over a 13 m bed %.3f %.3f %.3f.\n", shallow[0], shallow[1],
        shallow[2], deep[0], deep[1], deep[2]);
    const bool greener = shallow[1] / std::max(shallow[2], 1e-4f) > deep[1] / std::max(deep[2], 1e-4f);
    return greener && deep[2] > deep[0] ? 0 : 1;
}

/// <summary>Checks a reflected ray from flat water at 30 m hits a red wall at 40 m in either depth source.</summary>
int WaterReflection(std::vector<float> globals, std::vector<float> material, ID3DBlob* water,
                    const ComPtr<ID3D10Buffer>& waves)
{
    globals[20] = globals[22] = 0;
    globals[21] = 10;
    globals[34] = globals[35] = 1;
    material.resize(12);
    material.insert(material.end(), {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 2, 0, 0, 1, 2e-5f});
    const auto flat = ConstantTexture(0.5f, 0.5f, 0.0f);
    const auto wall = ConstantTexture((1.0f / 40.0f - 2e-5f) * 0.5f, 0, 0);
    const auto black = RandomTexture(0, 0);
    const auto red = ConstantTexture(1, 0, 0);
    const auto shade = [&](ID3D10ShaderResourceView* depth) {
        const auto out = Shade(water, kWaterAttributes, WaterPoint(0, 0, 30, !waves),
            {{0, Constants(globals)}, {1, Constants(material)}, {2, waves}, {5, {}}, {6, {}}},
            {{1, black}, {5, red}, {7, wall}, {9, black}, {10, black}, {11, black}, {12, flat}, {13, flat}, {23, depth}});
        return out.empty() ? NAN : out[0];
    };
    const float miss = shade(ConstantTexture(10000, 0, 0).Get());
    const float hit = shade(ConstantTexture(40, 0, 0).Get());
    const float fallback = shade(nullptr);
    std::printf("  Reflection red channel: miss %.3f, linear depth %.3f, hardware depth %.3f.\n", miss, hit, fallback);
    return hit > miss + 0.04f && std::fabs(hit - fallback) < 0.002f ? 0 : 1;
}

/// <summary>Adds the Base water texture pack to a shader's textures.</summary>
bool AddPack(std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>>& textures)
{
    for (UINT i = 0; i < graphics::water::kCount; ++i)
    {
        std::string error;
        ComPtr<ID3D10ShaderResourceView> view;
        view.Attach(graphics::water::LoadDds(device.Get(),
            std::filesystem::path(WATER_TEXTURES_BASE) / graphics::water::kFiles[i], error));
        if (!view)
        {
            std::printf("  %s.\n", error.c_str());
            return false;
        }
        textures.push_back({graphics::water::kFirstSlot + i, view});
    }
    return true;
}

// A boat moving along x at 8 m/s leaves foam on its centreline and along a Kelvin arm behind it, and none well to the
// side or ahead. A stationary one changes nothing.
/// <summary>Wake constants for every source from trails laid end to end, the sources without a trail empty.</summary>
std::vector<float> WakeSet(std::vector<float> trails)
{
    trails.resize(sizeof(graphics::wake::Set) / 4);
    return trails;
}

int WaterWake(const std::vector<float>& globals, const std::vector<float>& material, ID3DBlob* water,
              const ComPtr<ID3D10Buffer>& waves)
{
    const float raw = (1.0f / 120.0f - 2e-5f) / 2.0f;
    std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{{1u, ConstantTexture(0.3f, 0.35f, 0.4f)},
        {2u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {5u, ConstantTexture(0.1f, 0.2f, 0.25f)},
        {6u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {7u, ConstantTexture(raw, raw, raw)},
        {9u, ConstantTexture(0.0f, 0.0f, 0.0f)}, {10u, ConstantTexture(0.0f, 0.0f, 0.0f)},
        {11u, ConstantTexture(0.0f, 0.0f, 0.0f)}};
    if (!AddPack(textures))
        return 1;
    // Centreline, Kelvin arm 1.25 s back, far to the side, ahead.
    const float points[][2]{{-10.0f, 0.0f}, {-10.0f, 5.1f}, {-10.0f, 30.0f}, {12.0f, 0.0f}};
    std::vector<float> inputs;
    for (const auto& point : points)
    {
        const auto values = WaterPoint(point[0], point[1], 30.0f, !waves);
        inputs.insert(inputs.end(), values.begin(), values.end());
    }
    const auto sea = Constants(SeaConstants(4.0f, 0.0f));
    const auto shade = [&](float speed) {
        std::vector<float> wake;
        for (int i = 0; i < 16; ++i)
            wake.insert(wake.end(), {-2.0f * i * (speed > 0.0f ? 1.0f : 0.0f), 0.0f, 0.25f * i, speed});
        wake.insert(wake.end(), {16, 1.6f, 60, 4});
        return Shade(water, kWaterAttributes, inputs,
            {{0, Constants(globals)}, {1, Constants(material)}, {2, waves}, {5, Constants(WakeSet(wake))}, {6, sea}}, textures);
    };
    const auto none = Shade(water, kWaterAttributes, inputs,
        {{0, Constants(globals)}, {1, Constants(material)}, {2, waves}, {5, Constants(WakeSet({}))},
         {6, sea}}, textures);
    const auto moving = shade(8.0f), still = shade(0.0f);
    if (none.size() < 16 || moving.size() < 16 || still.size() < 16)
        return 1;
    float gain[4]{}, stillChange = 0.0f;
    for (int i = 0; i < 4; ++i)
    {
        const auto luma = [&](const std::vector<float>& out) {
            return 0.2126f * out[i * 4] + 0.7152f * out[i * 4 + 1] + 0.0722f * out[i * 4 + 2];
        };
        gain[i] = luma(moving) - luma(none);
        stillChange = std::max(stillChange, std::fabs(luma(still) - luma(none)));
    }
    std::printf("  Wake brightens the centreline by %.3f, the arm by %.3f, the side by %.4f and ahead by %.4f; "
        "a stationary source by %.4f.\n", gain[0], gain[1], gain[2], gain[3], stillChange);
    return gain[0] > 0.1f && gain[1] > 0.05f && std::fabs(gain[2]) < 1e-4f && std::fabs(gain[3]) < 1e-4f &&
        stillChange < 1e-4f ? 0 : 1;
}

// Rain drops break up the sea's surface in rings, so the change rain makes differs between neighbouring points.
int WaterRain(const std::vector<float>& globals, const std::vector<float>& material, ID3DBlob* water,
              const ComPtr<ID3D10Buffer>& waves)
{
    const float raw = (1.0f / 120.0f - 2e-5f) / 2.0f;
    std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{{1u, ConstantTexture(0.5f, 0.6f, 0.7f)},
        {2u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {5u, ConstantTexture(0.1f, 0.2f, 0.25f)},
        {6u, ConstantTexture(0.0f, 0.0f, 0.0f)}, {7u, ConstantTexture(raw, raw, raw)},
        {9u, ConstantTexture(0.0f, 0.0f, 0.0f)}, {10u, ConstantTexture(0.0f, 0.0f, 0.0f)},
        {11u, ConstantTexture(0.0f, 0.0f, 0.0f)}};
    if (!AddPack(textures))
        return 1;
    std::vector<float> inputs;
    for (int i = 0; i < 1024; ++i)
    {
        const auto values = WaterPoint(-2.0f + (i % 32) * 0.125f, (i / 32) * 0.125f, 30.0f, !waves);
        inputs.insert(inputs.end(), values.begin(), values.end());
    }
    const auto shade = [&](float rain) {
        return Shade(water, kWaterAttributes, inputs,
            {{0, Constants(globals)}, {1, Constants(material)}, {2, waves}, {6, Constants(SeaConstants(4.0f, rain))}},
            textures);
    };
    // Drops land in some places and not others, so the change rain makes varies from point to point.
    const auto dry = shade(0.0f), wet = shade(1.0f);
    if (dry.size() != wet.size() || dry.size() < 8)
        return 1;
    double change = 0.0, step = 0.0;
    for (size_t i = 1; i < dry.size() / 4; ++i)
    {
        const double here = wet[i * 4 + 1] - dry[i * 4 + 1], before = wet[(i - 1) * 4 + 1] - dry[(i - 1) * 4 + 1];
        change += std::fabs(here);
        step += std::fabs(here - before);
    }
    const size_t count = dry.size() / 4;
    std::printf("  Rain changes the sea's brightness by %.4f on average, by %.4f more or less between points 12.5 cm apart.\n",
        change / count, step / count);
    return step / count > 0.005 ? 0 : 1;
}
}

/// <summary>A 64 x 64 RGBA uint texture of light grid cells: half empty, the rest light indices up to 60.</summary>
ComPtr<ID3D10ShaderResourceView> LightGrid()
{
    std::vector<std::uint32_t> texels(64 * 64 * 4);
    for (auto& texel : texels)
        texel = Uniform(0.0f, 1.0f) < 0.5f ? 0u : static_cast<std::uint32_t>(Uniform(1.0f, 60.0f));
    const D3D10_TEXTURE2D_DESC desc{64, 64, 1, 1, DXGI_FORMAT_R32G32B32A32_UINT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{texels.data(), 64 * 16, 0};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> view;
    device->CreateTexture2D(&desc, &data, &texture);
    device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

/// <summary>Shades a 128 x 128 grid of ground 0.76 m apart, four samples to each 3.05 m repeat of the near atlas, with
/// Terrain Detail off and on. The detail must cut the correlation between points one repeat apart by a third. Writes
/// both grids side by side to terrain-repetition.pgm in the folder given, if any.</summary>
int TerrainRepetition(std::vector<float> globals, const char* folder = nullptr)
{
    // Sun from above, a grey sky, no fog colour and no point lights.
    for (int i = 0; i < 4; ++i)
    {
        globals[3 * 4 + i] = 1.0f;
        globals[4 * 4 + i] = i == 1 ? -1.0f : 0.0f;
        globals[10 * 4 + i] = 0.3f;
        globals[11 * 4 + i] = 0.3f;
        globals[13 * 4 + i] = 0.0f;
    }
    globals[0] = globals[1] = globals[2] = 0.0f;
    globals[8 * 4] = 0.0f;
    globals[8 * 4 + 1] = -100.0f;
    constexpr int kGrid = 128;
    constexpr float kSpacing = 1.0f / (0.328125f * 4.0f);
    const std::vector<Attribute> attributes{{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}, {"TEXCOORD", 2, {}, {}}};
    std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures;
    for (UINT slot : {1u, 2u, 6u, 8u, 9u})
        textures.push_back({slot, RandomTexture(0.2f, 0.8f)});
    textures.push_back({7u, ConstantTexture(0, 0, 0)});
    textures.push_back({11u, ConstantTexture(1, 1, 1)});
    const auto constants = Constants(globals);
    std::vector<std::vector<float>> luma;
    for (const char* level : {"0", "1"})
    {
        const auto terrain = Compile(graphics::sources::kTerrain, "main", "ps_4_0", {{"TERRAIN", level}});
        std::vector<float> grid(kGrid * kGrid);
        for (int quarter = 0; quarter < 4; ++quarter)
        {
            std::vector<float> inputs;
            for (int i = 0; i < static_cast<int>(kPoints); ++i)
            {
                const int x = (quarter & 1) * 64 + i % 64, z = (quarter >> 1) * 64 + i / 64;
                const float wx = 3000.0f + x * kSpacing, wz = -2000.0f + z * kSpacing;
                inputs.insert(inputs.end(), {0.5f, 0.5f, 0.5f, 0.5f, wx, 300.0f, wz, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f});
            }
            const auto shaded = Shade(terrain.Get(), attributes, inputs, {{0, constants}}, textures);
            if (shaded.size() != kPoints * 4)
                return 1;
            for (int i = 0; i < static_cast<int>(kPoints); ++i)
                grid[((quarter >> 1) * 64 + i / 64) * kGrid + (quarter & 1) * 64 + i % 64] =
                    0.3f * shaded[i * 4] + 0.6f * shaded[i * 4 + 1] + 0.1f * shaded[i * 4 + 2];
        }
        luma.push_back(grid);
    }
    // Correlation between each point and the point one repeat east of it.
    const auto correlation = [&](const std::vector<float>& grid) {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, n = 0;
        for (int z = 0; z < kGrid; ++z)
            for (int x = 0; x + 4 < kGrid; ++x)
            {
                const double a = grid[z * kGrid + x], b = grid[z * kGrid + x + 4];
                sa += a, sb += b, saa += a * a, sbb += b * b, sab += a * b, n += 1;
            }
        const double cov = sab / n - sa / n * sb / n;
        return cov / std::sqrt((saa / n - sa / n * sa / n) * (sbb / n - sb / n * sb / n) + 1e-12);
    };
    const double stock = correlation(luma[0]), detail = correlation(luma[1]);
    std::printf("  Terrain repetition: points one near atlas repeat apart correlate %.2f stock, %.2f with Terrain Detail.\n",
        stock, detail);
    if (folder)
    {
        std::ofstream image(std::filesystem::path(folder) / "terrain-repetition.pgm", std::ios::binary);
        image << "P5 " << kGrid * 2 << " " << kGrid << " 255\n";
        for (int z = 0; z < kGrid; ++z)
            for (int side = 0; side < 2; ++side)
                for (int x = 0; x < kGrid; ++x)
                    image.put(static_cast<char>(std::clamp(luma[side][z * kGrid + x] * 255.0f, 0.0f, 255.0f)));
    }
    return stock > 0.9 && detail < stock * 0.67 ? 0 : 1;
}

/// <summary>A 64 x 64 RGBA float texture filled per texel.</summary>
template <typename Fill>
ComPtr<ID3D10ShaderResourceView> FilledTexture(Fill fill)
{
    std::vector<float> texels(64 * 64 * 4);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
        {
            const auto value = fill(x, y);
            std::copy(value.begin(), value.end(), texels.begin() + (y * 64 + x) * 4);
        }
    const D3D10_TEXTURE2D_DESC desc{64, 64, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{texels.data(), 64 * 16, 0};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> view;
    device->CreateTexture2D(&desc, &data, &texture);
    device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

/// <summary>Shades 2 km of far terrain around a corner of four 1024 m texture zone blocks, green and tan in a checker,
/// with Terrain Detail off and on. Stock borders are straight; with the detail at least a fifth of the points on the
/// stock border lines must take the other zone's colour. Writes both side by side to terrain-zones.ppm in the folder
/// given, if any.</summary>
int TerrainZones(std::vector<float> globals, const char* folder)
{
    for (int i = 0; i < 4; ++i)
    {
        globals[3 * 4 + i] = 1.0f;
        globals[4 * 4 + i] = i == 1 ? -1.0f : 0.0f;
        globals[10 * 4 + i] = 0.3f;
        globals[11 * 4 + i] = 0.3f;
        globals[13 * 4 + i] = 0.0f;
    }
    globals[0] = globals[1] = globals[2] = 0.0f;
    constexpr int kGrid = 128;
    constexpr float kSpacing = 16.0f;
    const std::vector<Attribute> attributes{{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}, {"TEXCOORD", 2, {}, {}}};
    using Texel = std::array<float, 4>;
    // Zone map: one texel per 512 m, zones 0 and 1 in a checker. Flat colours: rows of zone 0 green, zone 1 tan.
    const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{
        {7u, FilledTexture([](int x, int y) { return Texel{((x / 2 + y / 2) & 1) / 255.0f, 0, 0, 1}; })},
        {1u, FilledTexture([](int x, int y) {
             const float v = 0.04f * (x % 5);
             return y < 4 ? Texel{0.25f + v, 0.45f, 0.2f, 1} : Texel{0.62f, 0.5f + v, 0.34f, 1};
         })},
        {0u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {2u, ConstantTexture(0.5f, 0.5f, 0.5f)},
        {6u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {8u, ConstantTexture(1, 0, 0)}, {9u, ConstantTexture(0, 0, 0)},
        {11u, ConstantTexture(1, 1, 1)}};
    const auto constants = Constants(globals);
    std::vector<std::vector<float>> colours;
    for (const char* level : {"0", "1"})
    {
        const auto distant = Compile(graphics::sources::kTerrain, "FarMain", "ps_4_0", {{"TERRAIN", level}});
        std::vector<float> grid(kGrid * kGrid * 3);
        for (int quarter = 0; quarter < 4; ++quarter)
        {
            std::vector<float> inputs;
            for (int i = 0; i < static_cast<int>(kPoints); ++i)
            {
                const int x = (quarter & 1) * 64 + i % 64, z = (quarter >> 1) * 64 + i / 64;
                const float wx = (x - kGrid / 2 + 0.5f) * kSpacing, wz = (z - kGrid / 2 + 0.5f) * kSpacing;
                inputs.insert(inputs.end(), {0.5f, 0.5f, wx / 32768.0f + 0.5f, wz / 32768.0f + 0.5f, wx, 300.0f, wz, 0.0f,
                    0.0f, -1.0f, 1.0f, 1.0f});
            }
            const auto shaded = Shade(distant.Get(), attributes, inputs, {{0, constants}}, textures);
            if (shaded.size() != kPoints * 4)
                return 1;
            for (int i = 0; i < static_cast<int>(kPoints); ++i)
                for (int c = 0; c < 3; ++c)
                    grid[(((quarter >> 1) * 64 + i / 64) * kGrid + (quarter & 1) * 64 + i % 64) * 3 + c] = shaded[i * 4 + c];
        }
        colours.push_back(grid);
    }
    // Points 2 to 30 m from the stock border lines: tan when red is the larger share.
    int bordering = 0, swapped = 0;
    for (int z = 0; z < kGrid; ++z)
        for (int x = 0; x < kGrid; ++x)
        {
            const float wx = (x - kGrid / 2 + 0.5f) * kSpacing, wz = (z - kGrid / 2 + 0.5f) * kSpacing;
            const float edge = std::min(std::fabs(std::remainder(wx, 1024.0f)), std::fabs(std::remainder(wz, 1024.0f)));
            if (edge > 30.0f)
                continue;
            const auto tan = [&](int side) { const float* c = &colours[side][(z * kGrid + x) * 3]; return c[0] > c[1] * 0.9f; };
            ++bordering;
            swapped += tan(0) != tan(1);
        }
    std::printf("  Terrain zones: %d of %d points within 30 m of a zone border change zone with Terrain Detail.\n", swapped,
        bordering);
    if (folder)
    {
        std::ofstream image(std::filesystem::path(folder) / "terrain-zones.ppm", std::ios::binary);
        image << "P6 " << kGrid * 2 << " " << kGrid << " 255\n";
        for (int z = 0; z < kGrid; ++z)
            for (int side = 0; side < 2; ++side)
                for (int x = 0; x < kGrid * 3; ++x)
                    image.put(static_cast<char>(std::clamp(colours[side][z * kGrid * 3 + x] * 255.0f, 0.0f, 255.0f)));
    }
    return swapped * 5 >= bordering ? 0 : 1;
}

/// <summary>Shades a 32 x 512 strip of paved road, 16 repeats of a surface texture with one dark crack across it,
/// lit from above with the camera at the strip's start, stock and with road anti-tiling. Anti-tiling must cut the
/// correlation between points one repeat apart by a third, and show every crack once at full strength. Writes both strips side by side to road-repetition.pgm in
/// the folder given, if any.</summary>
int RoadRepetition(const char* folder)
{
    std::vector<float> globals(145 * 4);
    for (int i = 0; i < 4; ++i)
    {
        globals[3 * 4 + i] = 1.0f;
        globals[4 * 4 + i] = i == 1 ? -1.0f : 0.0f;
        globals[10 * 4 + i] = 0.3f;
        globals[11 * 4 + i] = 0.3f;
    }
    globals[0 * 4 + 2] = 1.0f;
    globals[5 * 4 + 1] = 2.0f;
    globals[8 * 4 + 1] = -100.0f;
    std::vector<float> material{0, 0, 0, 0}, shadows(5 * 4);
    using Texel = std::array<float, 4>;
    const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{
        {0u, FilledTexture([](int x, int y) {
             const float grain = 0.45f + 0.1f * static_cast<float>((x * 37 + y * 91) % 7) / 7.0f;
             const float crack = std::abs(y - 20 - (x % 16 < 8 ? x % 8 : 8 - x % 8) / 2) < 2 ? 0.25f : 1.0f;
             return Texel{grain * crack, grain * crack, grain * crack, 1};
         })},
        {4u, ConstantTexture(1, 1, 1)}, {5u, ConstantTexture(0, 0, 0)}, {11u, ConstantTexture(1, 1, 1)},
        {1u, ConstantTexture(0, 0, 0)}, {2u, ConstantTexture(1, 1, 1)}, {12u, ConstantTexture(1, 1, 1)},
        {6u, FilledTexture([](int, int) { return Texel{0, 0, 0, 0}; })}};
    // The game's road sampler wraps.
    const D3D10_SAMPLER_DESC wrap{D3D10_FILTER_MIN_MAG_MIP_LINEAR, D3D10_TEXTURE_ADDRESS_WRAP, D3D10_TEXTURE_ADDRESS_WRAP,
        D3D10_TEXTURE_ADDRESS_WRAP, 0, 1, D3D10_COMPARISON_NEVER, {}, 0, D3D10_FLOAT32_MAX};
    ComPtr<ID3D10SamplerState> sampler;
    device->CreateSamplerState(&wrap, &sampler);
    ID3D10SamplerState* samplers[1]{sampler.Get()};
    device->PSSetSamplers(0, 1, samplers);
    const std::vector<Attribute> attributes{{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}, {"TEXCOORD", 2, {}, {}},
        {"TEXCOORD", 3, {}, {}}, {"TEXCOORD", 4, {}, {}}, {"TEXCOORD", 5, {}, {}}, {"TEXCOORD", 6, {}, {}},
        {"TEXCOORD", 7, {}, {}}, {"TEXCOORD", 8, {}, {}}};
    constexpr int kWide = 32, kLong = 512;
    constexpr float kMetres = 6.0f; // One surface repeat.
    // Luma at strip points (u across, v along in repeats), in batches of kPoints.
    const auto shadeStrip = [&](ID3DBlob* road, const std::vector<std::pair<float, float>>& points) {
        std::vector<float> values;
        for (size_t first = 0; first < points.size(); first += kPoints)
        {
            std::vector<float> inputs;
            for (size_t i = first; i < first + kPoints; ++i)
            {
                const auto [u, v] = points[std::min(i, points.size() - 1)];
                inputs.insert(inputs.end(), {0.5f, 0.5f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    u * 8.0f, 0.0f, v * kMetres, 1.0f, 0.0f, v, 0.0f, 0.0f, u * 0.25f, v, u * 0.25f, v,
                    u * 4.0f, v * 3.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f});
            }
            const auto shaded = Shade(road, attributes, inputs, {{0, Constants(globals)}, {1, Constants(material)},
                {4, Constants(shadows)}}, textures);
            if (shaded.size() != kPoints * 4)
                return std::vector<float>{};
            for (size_t i = 0; i < kPoints && first + i < points.size(); ++i)
                values.push_back(0.3f * shaded[i * 4] + 0.6f * shaded[i * 4 + 1] + 0.1f * shaded[i * 4 + 2]);
        }
        return values;
    };
    // The strip one point per pixel, and lengthwise lines 8 points per pixel for the crack check.
    constexpr int kFine = 8, kLines = 4;
    std::vector<std::pair<float, float>> pixels, fine;
    for (int z = 0; z < kLong; ++z)
        for (int x = 0; x < kWide; ++x)
            pixels.push_back({(x + 0.5f) / kWide, (z + 0.5f) / kWide});
    for (int line = 0; line < kLines; ++line)
        for (int z = 0; z < kLong * kFine; ++z)
            fine.push_back({(line + 0.5f) / kLines, (z + 0.5f) / (kWide * kFine)});
    std::vector<std::vector<float>> luma;
    std::vector<float> lines;
    for (const char* level : {"0", "1"})
    {
        const auto road = Compile(graphics::sources::kRoad, "main", "ps_4_0", {{"ROAD", level}});
        luma.push_back(shadeStrip(road.Get(), pixels));
        if (luma.back().size() != pixels.size())
            return 1;
        if (level[0] == '1')
            lines = shadeStrip(road.Get(), fine);
    }
    if (lines.size() != fine.size())
        return 1;
    samplers[0] = nullptr;
    device->PSSetSamplers(0, 1, samplers);
    // Correlation between each point and the point one repeat further along, in the first 30 m.
    const auto correlation = [&](const std::vector<float>& strip) {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, n = 0;
        for (int z = 0; z + kWide < static_cast<int>(30.0f / kMetres * kWide); ++z)
            for (int x = 0; x < kWide; ++x)
            {
                const double a = strip[z * kWide + x], b = strip[(z + kWide) * kWide + x];
                sa += a, sb += b, saa += a * a, sbb += b * b, sab += a * b, n += 1;
            }
        const double cov = sab / n - sa / n * sb / n;
        return cov / std::sqrt((saa / n - sa / n * sa / n) * (sbb / n - sb / n * sb / n) + 1e-12);
    };
    const double stock = correlation(luma[0]), detail = correlation(luma[1]);
    // Along each finely shaded line of the anti-tiled strip: every dip below 85% of the surface is a full-strength crack
    // (below 45%), and cracks stay at least 0.4 repeats apart.
    int ghosts = 0, doubled = 0;
    float closest = static_cast<float>(kLong);
    constexpr int kSteps = kLong * kFine, kRepeat = kWide * kFine;
    for (int line = 0; line < kLines; ++line)
    {
        const float* values = lines.data() + line * kSteps;
        std::vector<float> sorted(values, values + kSteps);
        std::nth_element(sorted.begin(), sorted.begin() + kSteps / 2, sorted.end());
        const float surface = sorted[kSteps / 2];
        // Each run of points below 85% of the surface is one dip, at its darkest point.
        int last = -kSteps;
        for (int z = 0; z < kSteps;)
        {
            if (values[z] >= 0.85f * surface)
            {
                ++z;
                continue;
            }
            int darkest = z;
            for (; z < kSteps && values[z] < 0.85f * surface; ++z)
                darkest = values[z] < values[darkest] ? z : darkest;
            if (values[darkest] > 0.45f * surface)
                ++ghosts;
            else
            {
                closest = std::min(closest, static_cast<float>(darkest - last) / kRepeat);
                doubled += darkest - last < 0.4f * kRepeat;
                last = darkest;
            }
        }
    }
    std::printf("  Road repetition: points one road surface repeat apart correlate %.2f stock, %.2f with anti-tiling; "
        "cracks at least %.2f repeats apart, %d doubled, %d faint.\n", stock, detail, closest, doubled, ghosts);
    if (folder)
    {
        std::ofstream image(std::filesystem::path(folder) / "road-repetition.pgm", std::ios::binary);
        image << "P5 " << kWide * 2 + 4 << " " << kLong << " 255\n";
        for (int z = 0; z < kLong; ++z)
            for (int side = 0; side < 2; ++side)
            {
                for (int x = 0; x < kWide; ++x)
                    image.put(static_cast<char>(std::clamp(luma[side][z * kWide + x] * 255.0f, 0.0f, 255.0f)));
                if (!side)
                    for (int gap = 0; gap < 4; ++gap)
                        image.put(static_cast<char>(255));
            }
    }
    return stock > 0.9 && detail < stock * 0.67 && !doubled && !ghosts ? 0 : 1;
}

/// <summary>Shades random road points through the stock paved road pixel shader and the translation, with shadows
/// off, hard and soft, and alpha test on. Road anti-tiling must differ.</summary>
int RoadParity()
{
    int failures = 0;
    std::vector<float> globals(145 * 4);
    for (auto& value : globals)
        value = Uniform(-1.0f, 1.0f);
    globals[8 * 4] = 0.02f;
    globals[8 * 4 + 1] = 32.0f;
    for (int i = 15; i < 80; ++i)
        globals[i * 4 + 3] = Uniform(0.0001f, 0.01f);
    // Shadow tap spacing.
    globals[12 * 4 + 3] = 0.002f;
    std::vector<float> material{Uniform(0.5f, 2.0f), 0, 0, 0};
    std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures;
    for (UINT slot : {0u, 1u, 2u, 4u, 5u, 11u, 12u})
        textures.push_back({slot, RandomTexture(0.0f, 1.0f)});
    textures.push_back({6u, LightGrid()});
    const std::vector<Attribute> attributes{{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 0, 0}},
        {"TEXCOORD", 1, {0, 0, 0, 0}, {1, 1, 1, 0}}, {"TEXCOORD", 2, {0, 0, 0, 0}, {1, 1, 1, 0}},
        {"TEXCOORD", 3, {0, 0, 0, 0}, {1, 1, 1, 0}}, {"TEXCOORD", 4, {-100, 0, -100, 0}, {100, 50, 100, 1}},
        {"TEXCOORD", 5, {0, 0, 0, 0}, {1, 40, 1, 1}}, {"TEXCOORD", 6, {0, 0, 0, 0}, {1, 40, 1, 40}},
        {"TEXCOORD", 7, {-50, -50, 0, 0}, {50, 50, 4, 60}}, {"TEXCOORD", 8, {-1, -1, -1, 0}, {1, 1, 1, 3}}};
    const std::vector<Attribute> dirt{{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 1, 0}}, {"TEXCOORD", 1, {0, 0, 0, 0}, {1, 1, 1, 0}},
        {"TEXCOORD", 2, {0, 0, 0, 0}, {1, 1, 1, 0}}, {"TEXCOORD", 3, {0, 0, 0, 0}, {1, 1, 1, 0}},
        {"TEXCOORD", 4, {-100, 0, -100, 0}, {100, 50, 100, 1}}, {"TEXCOORD", 5, {-1, -1, -1, 0}, {1, 1, 1, 3}},
        {"TEXCOORD", 6, {0, 0, 0, 0}, {1, 40, 1, 40}}};
    for (const auto& [entry, checksum, kind] :
        {std::tuple{"main", "b99e49187446ce5d3a12bd9c263428ee", "Paved road"},
         std::tuple{"DirtMain", "d72d14486cbfcde60ee8a9ca513e55c6", "Dirt road"}})
    for (const char* level : {"0", "1"})
    {
        const auto stock = Stock(checksum);
        const auto road = Compile(graphics::sources::kRoad, entry, "ps_4_0", {{"ROAD", level}});
        const bool tiling = level[0] == '1';
        for (int mode = 0; mode < 4; ++mode)
        {
            // Shadows off, hard, soft; then soft with the alpha test.
            std::vector<float> shadows(5 * 4);
            const std::uint32_t on = 1;
            std::memcpy(&shadows[12], &on, 4 * (mode > 0));
            std::memcpy(&shadows[13], &on, 4 * (mode > 1));
            std::memcpy(&shadows[15], &on, 4 * (mode > 2));
            shadows[16] = 0.4f;
            const std::string name = std::string(kind) + (tiling ? " anti-tiling against stock" : "") + ", shadows " +
                (mode == 0 ? "off" : mode == 1 ? "hard" : mode == 2 ? "soft" : "soft and alpha test");
            const int differ = PixelParity(name.c_str(), stock, road.Get(), entry[0] == 'm' ? attributes : dirt, 1,
                {{0, Constants(globals)}, {1, Constants(material)}, {4, Constants(shadows)}}, textures);
            failures += tiling ? (mode == 0 && differ == 0) : differ;
        }
    }
    return failures;
}

/// <summary>Shades a 1.6 km square over a 150 m hill lit by a low sun from +x, through the near and far terrain shaders,
/// stock and with Terrain Smoothing. Smoothed near shading must follow the stock near normal turned by the hill's slope
/// (correlation above 0.95) and match stock near on flat ground within 0.5%, and the smoothed far shader must match the stock far shader given the same hill's exact slope map within 3%.
/// Writes near stock, near smoothed and far smoothed side by side to terrain-smoothing.pgm in the folder given, if
/// any.</summary>
int TerrainSmoothing(std::vector<float> globals, const char* folder)
{
    for (int i = 0; i < 4; ++i)
    {
        globals[3 * 4 + i] = 1.0f;
        globals[4 * 4 + i] = i == 0 ? -0.6f : i == 1 ? -0.8f : 0.0f;
        globals[10 * 4 + i] = 0.0f;
        globals[11 * 4 + i] = 0.0f;
        globals[13 * 4 + i] = 0.0f;
    }
    globals[0] = globals[1] = 0.0f;
    globals[2] = 1.0f;
    globals[8 * 4] = 0.0f;
    globals[8 * 4 + 1] = -100.0f;
    constexpr float kSigma = 300.0f, kRise = 150.0f, kSpacing = 25.0f;
    const auto height = [&](float x, float z) { return 200.0f + kRise * std::exp(-(x * x + z * z) / (2 * kSigma * kSigma)); };
    // The 16 m height map, flat at 200 m away from the hill.
    constexpr UINT kMap = 2048;
    std::vector<float> map(kMap * kMap, 200.0f);
    for (UINT z = 900; z < 1148; ++z)
        for (UINT x = 900; x < 1148; ++x)
            map[z * kMap + x] = height((x + 0.5f) * 16.0f - 16384.0f, (z + 0.5f) * 16.0f - 16384.0f);
    const D3D10_TEXTURE2D_DESC desc{kMap, kMap, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{map.data(), kMap * 4, 0};
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> heights;
    device->CreateTexture2D(&desc, &data, &texture);
    device->CreateShaderResourceView(texture.Get(), nullptr, &heights);
    using Texel = std::array<float, 4>;
    // The far shader's world slope map: the hill's gradient / 4.263 over 64 texels of 25 m, as the shader reads it.
    const auto slopeMap = FilledTexture([&](int x, int z) {
        const float wx = (x - 32 + 0.5f) * kSpacing, wz = (z - 32 + 0.5f) * kSpacing, e = 0.5f;
        const float gx = (height(wx + e, wz) - height(wx - e, wz)) / (2 * e), gz = (height(wx, wz + e) - height(wx, wz - e)) / (2 * e);
        return Texel{gx / 4.263371f * 0.5f + 0.5f, gz / 4.263371f * 0.5f + 0.5f, 0, 1};
    });
    const std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures{{24u, heights}, {0u, slopeMap},
        {1u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {2u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {6u, ConstantTexture(0, 0, 0)},
        {7u, ConstantTexture(0, 0, 0)}, {8u, ConstantTexture(0.5f, 0.5f, 0.5f)}, {9u, ConstantTexture(0, 0, 0)},
        {11u, ConstantTexture(1, 1, 1)}, {10u, LightGrid()}};
    const std::vector<Attribute> attributes{{"TEXCOORD", 0, {}, {}}, {"TEXCOORD", 1, {}, {}}, {"TEXCOORD", 2, {}, {}}};
    const auto constants = Constants(globals);
    std::vector<std::vector<float>> luma;
    std::vector<float> truth(kPoints), nearTruth(kPoints);
    for (const auto& [entry, smooth] : {std::pair{"main", "0"}, std::pair{"main", "1"}, std::pair{"FarMain", "0"},
             std::pair{"FarMain", "1"}})
    {
        const auto shader = Compile(graphics::sources::kTerrain, entry, "ps_4_0", {{"SMOOTH", smooth}});
        std::vector<float> inputs;
        for (int i = 0; i < static_cast<int>(kPoints); ++i)
        {
            const float wx = (i % 64 - 32 + 0.5f) * kSpacing, wz = (i / 64 - 32 + 0.5f) * kSpacing;
            // Slope map texel centres for the far shader: the map's 64 texels span the square.
            const float u = (i % 64 + 0.5f) / 64.0f, v = (i / 64 + 0.5f) / 64.0f;
            inputs.insert(inputs.end(), {0.5f, 0.5f, u, v, wx, height(wx, wz), wz, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f});
            const float e = 0.5f;
            const float gx = (height(wx + e, wz) - height(wx - e, wz)) / (2 * e), gz = (height(wx, wz + e) - height(wx, wz - e)) / (2 * e);
            const float n[3]{-gx, 1.0f, -gz}, length = std::sqrt(n[0] * n[0] + 1.0f + n[2] * n[2]);
            truth[i] = std::max(0.0f, (n[0] * 0.6f + n[1] * 0.8f) / length);
            // The stock near normal with these maps leans by the fixed slope (1, 1); turned by the hill's normal.
            const float m[3]{n[0] / length, n[1] / length, n[2] / length}, axis[3]{m[2], 0.0f, -m[0]};
            const float tilt = 4.263371f, rise = 1.0f / std::sqrt(2 * tilt * tilt + 1.0f);
            const float s[3]{tilt * rise, rise, tilt * rise};
            const float along = (axis[0] * s[0] + axis[2] * s[2]) / (1.0f + m[1]);
            const float turned[3]{m[1] * s[0] + (axis[1] * s[2] - axis[2] * s[1]) + axis[0] * along,
                m[1] * s[1] + (axis[2] * s[0] - axis[0] * s[2]),
                m[1] * s[2] + (axis[0] * s[1] - axis[1] * s[0]) + axis[2] * along};
            nearTruth[i] = std::max(0.0f, turned[0] * 0.6f + turned[1] * 0.8f);
        }
        const auto shaded = Shade(shader.Get(), attributes, inputs, {{0, constants}}, textures);
        if (shaded.size() != kPoints * 4)
            return 1;
        std::vector<float> values(kPoints);
        for (UINT i = 0; i < kPoints; ++i)
            values[i] = 0.3f * shaded[i * 4] + 0.6f * shaded[i * 4 + 1] + 0.1f * shaded[i * 4 + 2];
        luma.push_back(values);
    }
    const auto correlation = [&](const std::vector<float>& a, const std::vector<float>& b) {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
        for (UINT i = 0; i < kPoints; ++i)
            sa += a[i], sb += b[i], saa += a[i] * a[i], sbb += b[i] * b[i], sab += a[i] * b[i];
        const double n = kPoints, cov = sab / n - sa / n * sb / n;
        return cov / std::sqrt(std::max((saa / n - sa / n * sa / n) * (sbb / n - sb / n * sb / n), 0.0) + 1e-12);
    };
    double worst = 0.0, flatGap = 0.0, flatNear = 0.0, flatFar = 0.0;
    int flats = 0;
    for (UINT i = 0; i < kPoints; ++i)
    {
        worst = std::max(worst, std::fabs(static_cast<double>(luma[3][i]) - luma[2][i]) / std::max(luma[2][i], 0.05f));
        // Flat ground: the hill's slope there is below 0.1 degrees.
        const float wx = (static_cast<int>(i % 64) - 32 + 0.5f) * kSpacing, wz = (static_cast<int>(i / 64) - 32 + 0.5f) * kSpacing;
        if ((height(wx, wz) - 200.0f) * std::sqrt(wx * wx + wz * wz) / (kSigma * kSigma) > 0.002f)
            continue;
        flatGap = std::max(flatGap, std::fabs(static_cast<double>(luma[1][i]) - luma[0][i]) / luma[0][i]);
        flatNear += luma[0][i], flatFar += luma[2][i], ++flats;
    }
    const double stock = correlation(luma[0], nearTruth), smooth = correlation(luma[1], nearTruth);
    std::printf("  Terrain smoothing: near shading follows the hill's slope %.2f stock, %.2f smoothed; flat ground within "
        "%.2f%% of stock near; smoothed far shading within %.1f%% of the stock far shader on the exact slope map. Flat "
        "ground: stock near %.3f, far %.3f.\n", stock, smooth, flatGap * 100.0, worst * 100.0, flatNear / std::max(flats, 1),
        flatFar / std::max(flats, 1));
    if (folder)
    {
        float top = 0.0f;
        for (const auto& values : luma)
            for (float value : values)
                top = std::max(top, value);
        std::ofstream image(std::filesystem::path(folder) / "terrain-smoothing.pgm", std::ios::binary);
        image << "P5 " << 64 * 3 + 8 << " 64 255\n";
        for (int z = 63; z >= 0; --z)
            for (int side : {0, 1, 3})
            {
                for (int x = 0; x < 64; ++x)
                    image.put(static_cast<char>(std::clamp(luma[side][z * 64 + x] / top * 255.0f, 0.0f, 255.0f)));
                if (side != 3)
                    for (int gap = 0; gap < 4; ++gap)
                        image.put(static_cast<char>(255));
            }
    }
    return smooth > 0.95 && flats > 0 && flatGap < 0.005 && worst < 0.03 ? 0 : 1;
}

/// <summary>Shades random terrain points through the stock near terrain pixel shader and the translation, then runs
/// random grid vertices through both vertex shaders. Terrain Detail must differ, which proves the check bites.</summary>
int TerrainParity(const char* folder)
{
    int failures = 0;
    std::vector<float> globals(145 * 4);
    for (auto& value : globals)
        value = Uniform(-1.0f, 1.0f);
    // Light grid cell scale and offset, and the point light ranges.
    globals[8 * 4] = 0.02f;
    globals[8 * 4 + 1] = 32.0f;
    for (int i = 15; i < 80; ++i)
        globals[i * 4 + 3] = Uniform(0.0001f, 0.01f);
    for (const char* level : {"0", "1"})
    {
        const bool detail = level[0] == '1';
        const auto terrain = Compile(graphics::sources::kTerrain, "main", "ps_4_0", {{"TERRAIN", level}});
        std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures;
        for (UINT slot : {1u, 2u, 6u, 8u, 9u, 11u})
            textures.push_back({slot, RandomTexture(0.0f, 1.0f)});
        textures.push_back({7u, RandomTexture(0.0f, 0.03f)});
        textures.push_back({10u, LightGrid()});
        const int differ = PixelParity(detail ? "Terrain Detail against stock" : "Near terrain",
            Stock("9843ee84b460c7eada04c9f9462dbc34"), terrain.Get(),
            {{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 1, 1}}, {"TEXCOORD", 1, {-16000, 0, -16000, 0}, {16000, 1500, 16000, 3}},
             {"TEXCOORD", 2, {0, -1, 0, 0}, {1, 1, 1, 1}}},
            1, {{0, Constants(globals)}}, textures);
        failures += detail ? differ == 0 : differ;
        const auto vertex = Compile(graphics::sources::kTerrain, "VertexMain", "vs_4_0", {{"TERRAIN", level}, {"VERTEX", "1"}});
        std::vector<float> camera(28 * 4), view(5 * 4), patch(3 * 4);
        for (auto* values : {&camera, &view, &patch})
            for (auto& value : *values)
                value = Uniform(-2.0f, 2.0f);
        // Texture tiers fade from 40 and 80 m over 20 and 50 m.
        view[16] = 40.0f;
        view[17] = 0.05f;
        view[18] = 80.0f;
        view[19] = 0.02f;
        const int vertexDiffer = VertexParity(detail ? "Terrain Detail vertices against stock" : "Near terrain vertices",
            Stock("387ccb38f5cadb7c20c4370b24440e88"), vertex.Get(),
            {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}},
            {{-60, 60}, {0, 100}, {-60, 60}, {0, 100}},
            {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 4, 0}, {"TEXCOORD", 1, 0, 4, 0}, {"TEXCOORD", 2, 0, 4, 0},
             {"TEXCOORD", 4, 0, 3, 0}, {"TEXCOORD", 5, 0, 3, 0}, {"TEXCOORD", 6, 0, 3, 0}}, 100,
            {{0, Constants(camera)}, {1, Constants(view)}, {2, Constants(patch)}});
        failures += detail ? vertexDiffer == 0 : vertexDiffer;
        for (const auto& [entry, checksum, label] :
            {std::tuple{"BlendMain", "b907dfc955d787e35fae37c36883975a", "Blend terrain"},
             std::tuple{"FarMain", "01d51baee05461775c1d0ff4606c6635", "Far terrain"}})
        {
            const auto distant = Compile(graphics::sources::kTerrain, entry, "ps_4_0", {{"TERRAIN", level}});
            std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> maps;
            for (UINT slot : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 8u, 9u, 11u})
                maps.push_back({slot, RandomTexture(0.0f, 1.0f)});
            maps.push_back({7u, RandomTexture(0.0f, 0.03f)});
            const std::string name = std::string(label) + (detail ? " with Terrain Detail against stock" : "");
            const int farDiffer = PixelParity(name.c_str(), Stock(checksum), distant.Get(),
                {{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 1, 1}}, {"TEXCOORD", 1, {-16000, 0, -16000, 0}, {16000, 1500, 16000, 3}},
                 {"TEXCOORD", 2, {0, -1, 0, 0}, {1, 1, 1, 1}}},
                1, {{0, Constants(globals)}}, maps);
            failures += detail ? farDiffer == 0 : farDiffer;
        }
    }
    return failures + TerrainRepetition(globals, folder) + TerrainZones(globals, folder) +
        TerrainSmoothing(globals, folder);
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("Usage: Parity <DX10_Shaders_F.shader_bundle>\n");
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    bundle.assign(std::istreambuf_iterator<char>(file), {});
    // Some stock shaders, such as the HBAO passes, are embedded in the executable next to the bundle.
    std::ifstream executable(std::filesystem::path(argv[1]).parent_path() / "JustCause2.exe", std::ios::binary);
    bundle.insert(bundle.end(), std::istreambuf_iterator<char>(executable), {});
    if (bundle.empty() || FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0,
            D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION, &device)))
    {
        std::printf("Could not read %s or create a WARP device.\n", argv[1]);
        return 3;
    }
    D3D10_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D10_TEXTURE_ADDRESS_WRAP;
    samplerDesc.MaxLOD = D3D10_FLOAT32_MAX;
    ComPtr<ID3D10SamplerState> sampler;
    device->CreateSamplerState(&samplerDesc, &sampler);
    ID3D10SamplerState* samplers[16];
    for (auto& s : samplers)
        s = sampler.Get();
    device->PSSetSamplers(0, 16, samplers);
    device->VSSetSamplers(0, 16, samplers);
    D3D10_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D10_FILL_SOLID;
    rasterDesc.CullMode = D3D10_CULL_NONE;
    rasterDesc.DepthClipEnable = TRUE;
    ComPtr<ID3D10RasterizerState> raster;
    device->CreateRasterizerState(&rasterDesc, &raster);
    device->RSSetState(raster.Get());

    int failures = 0;
    // Pixel globals, water material and wave constants captured at midday on the sea, jittered per run.
    const auto globals = Floats({0, 30, 28.14345f, 1, 2.165606f, 2.454581f, 2.243836f, 1.99998f, 1, 1, 1, -5.0001E-06f,
        5.472976f, 5.05051f, 4.054325f, 1, 0.3664676f, -0.6633476f, -0.6524351f, 1, 12023.98f, 244.7525f, -8997.34f, 1,
        -0.6829226f, 0.09611977f, 0.7241393f, 1, 12196, 244.7525f, -9180, 0, 0.25f, 64, 0.000390625f, 0.0006944445f, 1, 0,
        0.9f, 0.1f, 0.003271292f, 0.09045404f, 0.04248641f, 0.15f, 0.5674564f, 0.4832467f, 0.2929851f, 1, 0.5707276f,
        0.5737008f, 0.3354715f, 0.0004882812f, 0.01266372f, 0.2697079f, 0.6277983f, 0.001f, 0.01517524f, 0.09387587f,
        0.124741f, 0.3f});
    const auto material = Floats({4.1556f, 4.1556f, 4.1556f, 256, 2, 2E-05f, 0.24f, 0.045f, -0.36652f, 0.66345f, 0.65254f,
        0, 0.46955f, -3.146E-06f, 0.44283f, 0, 0.023944f, 0.36137f, -0.025386f, 0, 24048, 489.5f, -17994, 2, 0.9234f,
        -0.091225f, -0.90409f, 2E-05f});
    const auto waves = Floats({0.019531f, 1, -1.6184f, -1.2138f, -0.010526f, 1.0526f, 0.05f, 0.025f, 0, 0.0097656f,
        0.0036316f, 0});
    // Three runs with fresh constants and textures must match. Enhanced water must not, which proves the check bites.
    for (int run = 0; run < 4; ++run)
    {
        const bool enhanced = run == 3;
        const auto water = Compile(graphics::sources::kWater, "main", "ps_4_0", {{"WATER", enhanced ? "1" : "0"}});
        std::vector<std::pair<UINT, ComPtr<ID3D10ShaderResourceView>>> textures;
        for (UINT slot : {1u, 2u, 5u, 6u, 9u, 10u, 11u})
            textures.push_back({slot, RandomTexture(0.0f, 1.0f)});
        textures.push_back({7u, RandomTexture(0.2f, 1.0f)});
        std::vector<Attribute> attributes{{"TEXCOORD", 0, {0, 0, 0, 0}, {40, 40, 0, 0}},
             {"TEXCOORD", 1, {-500, -500, -500, 0}, {500, 500, 500, 0}},
             {"TEXCOORD", 2, {0, 0, 0, 0}, {30, 30, 1, 4}},
             {"TEXCOORD", 3, {0, 0, 0, 0}, {1, 0.3f, 0, 0}},
             {"TEXCOORD", 4, {-1, -1, -1, 0.5f}, {1, 1, 1, 3000}},
             {"TEXCOORD", 5, {0.1f, 0.1f, 1, 0}, {500, 500, 600, 0}}};
        if (enhanced)
            attributes.insert(attributes.end(), {{"TEXCOORD", 6, {0, 0, 0, 0}, {0, 0, 0, 30}}, {"TEXCOORD", 7, {0, 0, -1, 0}, {30, 30, 1, 1}}});
        const int differ = PixelParity(enhanced ? "Enhanced water against stock" : "Water",
            Stock("d0d4a989122269d0fac11f5cf803d3c6"), water.Get(), attributes,
            2, {{0, Constants(Jitter(globals))}, {1, Constants(Jitter(material))}, {2, Constants(Jitter(waves))},
                {6, Constants(SeaConstants(6.0f, 0.0f))}}, textures);
        failures += enhanced ? differ == 0 : differ;
    }
    // The water grid in the vertex shader's frame, with captured-like constants: camera near the origin, waves fading
    // out by 100 m. Enhanced water adds the sea, so it must differ.
    for (const char* level : {"0", "1"})
    {
        const bool enhanced = level[0] == '1';
        const auto waterVertex = Compile(graphics::sources::kWater, "VertexMain", "vs_4_0", {{"WATER", level}, {"VERTEX", "1"}});
        std::vector<float> vertexGlobals(56);
        for (auto& value : vertexGlobals)
            value = Uniform(-1.0f, 1.0f);
        const int differ = VertexParity(enhanced ? "Water vertices with waves against stock" : "Water vertices",
            Stock("3ca05b32b98a8d7be6779fb44f37f577"), waterVertex.Get(),
            {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}},
            {{-300, 300}, {-300, 300}, {-2, 2}, {1, 1}},
            {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 2, 0}, {"TEXCOORD", 1, 0, 3, 0}, {"TEXCOORD", 2, 0, 4, 0},
             {"TEXCOORD", 3, 0, 4, 0}, {"TEXCOORD", 4, 0, 4, 0}, {"TEXCOORD", 5, 0, 3, 0}},
            96,
            {{0, Constants(vertexGlobals)},
             {1, Constants({0.3f, 0.6f, 0.7f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1f, 0.2f, 0.3f, 1})},
             {2, Constants({Uniform(-20, 20), Uniform(-20, 20), 230, 0.01f, 0.3f, 0.5f, Uniform(0, 1), Uniform(0, 1),
                 -0.01f, 1.0f, 0.02f, 0.5f, 0.25f, 0, 0, 0})},
             {3, Constants({1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 200})}, {4, Constants({0, 0, 0, 0, 2, 2e-5f, 0, 0})},
             {6, Constants(SeaConstants(6.0f, 0.0f))}},
            {{0u, RandomTexture(-1.0f, 1.0f)}, {1u, RandomTexture(-1.0f, 1.0f)}, {2u, RandomTexture(0.0f, 1.0f)},
             {7u, RandomTexture(0.0f, 0.001f)}});
        failures += enhanced ? differ == 0 : differ;
    }
    for (const char* level : {"0", "1"})
    {
        const bool enhanced = level[0] == '1';
        const auto precipitation = Compile(graphics::sources::kPrecipitation, "VertexMain", "vs_4_0", {{"PRECIPITATION", level}});
        std::vector<float> weatherGlobals(36);
        for (auto& value : weatherGlobals)
            value = Uniform(-1.0f, 1.0f);
        const int differ = VertexParity(enhanced ? "Enhanced precipitation against stock" : "Precipitation",
            Stock("8876374aa8d3086eba6f29812868d387"), precipitation.Get(),
            {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
             {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0},
             {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D10_INPUT_PER_VERTEX_DATA, 0}},
            {{-20, 20}, {-20, 20}, {-20, 20}, {0, 6}, {-20, 20}, {-20, 20}, {-20, 20}, {0, 6}, {0, 1}, {0, 1}, {0, 262144},
             {0, 0}},
            {{"SV_Position", 0, 0, 4, 0}, {"COLOR", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 2, 0}}, 40,
            {{0, Constants(weatherGlobals)}, {1, Constants({0.2f, -0.1f, 0.3f, 0, 0.1f, 0.12f, 0.14f, 0.5f})}});
        failures += enhanced ? differ == 0 : differ;
    }
    const auto sky = Compile(graphics::sources::kSky, "PixelMain", "ps_4_0", {{"SKY", "0"}});
    failures += PixelParity("Sky", Stock("0610ee5bd8c0e3e2adc27adc02a2dc20"), sky.Get(),
        {{"TEXCOORD", 0, {0, -0.2f, 0, -0.2f}, {1, 1.2f, 1, 1.2f}}}, 1,
        {{1, Constants({Uniform(0, 1), 0, 0, 0})}}, {{0, RandomTexture(0.0f, 1.0f)}});
    const auto glow = Compile(graphics::sources::kGlow, "PixelMain", "ps_4_0", {});
    failures += PixelParity("Light glow", Stock("75a9103412770084e63989bfdd84e9d8"), glow.Get(),
        {{"TEXCOORD", 0, {0, 0, -1, 0}, {1, 1, 4, 0}}, {"COLOR", 0, {0, 0, 0, 0}, {2, 2, 2, 2}}}, 1,
        {{0, Constants(Jitter(globals))}}, {{0, RandomTexture(0.0f, 1.0f)}});

    const auto skyVertex = Compile(graphics::sources::kSky, "VertexMain", "vs_4_0", {{"SKY", "0"}, {"VERTEX", "1"}});
    failures += VertexParity("Sky vertices", Stock("cc72c320a5b33312168b4faccd1c44c8"), skyVertex.Get(),
        {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
         {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0}},
        {{-100, 100}, {0, 100}, {-100, 100}, {0, 1}, {0, 1}, {0, 1}, {0, 0}, {0, 0}},
        {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 4, 0}}, 32,
        {{1, Constants({1.5033f, 0.064061f, -2.408E-06f, 0.24079f, -7.5495E-06f, 2.7417f, 9.6121E-07f, -0.09612f, 0.37481f,
            -0.25689f, 9.6581E-06f, -0.96581f, 0, 0, 0.50001f, 0.00048828f, 0.51562f, 0.57812f, 0, 0})}});
    const auto star = Compile(graphics::sources::kStars, "PixelMain", "ps_4_0", {{"STARS", "0"}});
    failures += PixelParity("Stars", Stock("5d0c83ebc6c6e19a64afb20ca3e4b49b"), star.Get(),
        {{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 0, 0}}}, 1, {{1, Constants({0, 0, 0, Uniform(0, 1)})}},
        {{0, RandomTexture(0.0f, 1.0f)}});
    const auto starVertex = Compile(graphics::sources::kStars, "VertexMain", "vs_4_0", {{"STARS", "0"}, {"VERTEX", "1"}});
    std::vector<float> starGlobals(20);
    for (auto& value : starGlobals)
        value = Uniform(-2.0f, 2.0f);
    failures += VertexParity("Star vertices", Stock("7db0cbfa576704eeab7f9188c78aa75f"), starVertex.Get(),
        {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}},
        {{-1, 1}, {-1, 1}, {-1, 1}, {0, 3}},
        {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 2, 0}}, 24, {{1, Constants(starGlobals)}});
    failures += !Compile(graphics::sources::kStars, "PixelMain", "ps_4_0", {{"STARS", "1"}}) ||
        !Compile(graphics::sources::kStars, "VertexMain", "vs_4_0", {{"STARS", "1"}, {"VERTEX", "1"}});
    const auto glowVertex = Compile(graphics::sources::kGlow, "VertexMain", "vs_4_0", {});
    std::vector<float> vertexGlobals(56);
    for (auto& value : vertexGlobals)
        value = Uniform(-2.0f, 2.0f);
    failures += VertexParity("Light glow vertices", Stock("319c9073188359a058b1a602b90a2328"), glowVertex.Get(),
        {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
         {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0},
         {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D10_INPUT_PER_VERTEX_DATA, 0}},
        {{-5, 5}, {-5, 5}, {-5, 5}, {0, 0}, {0, 1}, {0, 1}, {0, 0.5f}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {0, 1}},
        {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 3, 0}, {"COLOR", 0, 0, 4, 0}}, 44,
        {{0, Constants(vertexGlobals)},
         {1, Constants({1.2f, 0.1f, 0, 0, 0, 1, 0.2f, 0, 0.1f, 0, 0.9f, 0, 30, 5, -12, 1, 1, 0.5f, 0.25f, 1})},
         {2, Constants({0.7f, 0, 0.7f, 0, 0, 1, 0, 0})}});

    // Every enhanced level must at least compile.
    failures += !Compile(graphics::sources::kGlow, "PixelMain", "ps_4_0", {{"SOFT", "1"}, {"EDGE", "0.5"}}) ||
        !Compile(graphics::sources::kGlow, "VertexMain", "vs_4_0", {{"SOFT", "1"}, {"EDGE", "0.5"}});
    // Without wind the enhanced grid must reproduce the stock flat tile, including overlap and reflection coordinates.
    const auto grid = Compile(graphics::sources::kWater, "VertexMain", "vs_4_0",
        {{"WATER", "1"}, {"VERTEX", "1"}, {"STANDARD_GRID", "1"}});
    std::vector<float> tileGlobals(56);
    for (auto& value : tileGlobals)
        value = Uniform(-1.0f, 1.0f);
    tileGlobals[17] = 220.0f;
    for (bool windy : {false, true})
    {
        auto sea = SeaConstants(10.0f, 0.0f);
        if (!windy)
            std::fill(sea.begin(), sea.end(), 0.0f);
        const int differ = VertexParity(windy ? "Standard grid with waves" : "Standard grid",
            Stock("3cc8ecc341c0743a53831db4fc6caa49"), grid.Get(),
            {{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0}}, {{0, 1}, {0, 1}},
            {{"SV_Position", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 4, 0}, {"TEXCOORD", 1, 0, 4, 0},
             {"TEXCOORD", 2, 0, 4, 0}, {"TEXCOORD", 3, 0, 3, 0}, {"TEXCOORD", 4, 0, 4, 0}}, 92,
            {{0, Constants(tileGlobals)},
             {1, Constants({0.3f, 0.6f, 0.7f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1f, 0.2f, 0.3f, 1})},
             {2, Constants({-50, 200, -50, 100})}, {6, Constants(sea)}});
        failures += windy ? differ < 1000 : differ;
    }
    for (const char* level : {"1", "2"})
        failures += !Compile(graphics::sources::kSky, "PixelMain", "ps_4_0", {{"SKY", level}}) ||
            !Compile(graphics::sources::kSky, "VertexMain", "vs_4_0", {{"SKY", level}, {"VERTEX", "1"}});
    failures += !Compile(graphics::sources::kHidden, "main", "ps_4_0", {});
    const std::vector<float> occlusionGlobals{1280, 720, 1.0f / 1280, 1.0f / 720, 1.2f, 2.1f, 0.83f, 0.48f, 8, 6, 0.3f, 0.29f,
        2, 4, 0.5f, 1.7f, 2560, 1440, 1.0f / 2560, 1.0f / 1440, 10, Uniform(8, 20), Uniform(0, 40), Uniform(0.001f, 0.02f),
        0.25f, Uniform(0, 0.5f), Uniform(0, 1), 0.5f, Uniform(0.5f, 2.0f), 1, 0, 0, 0.1f, 4, 0, 0};
    for (const char* level : {"0", "1"})
    {
        const bool enhanced = level[0] == '1';
        const auto occlusion = Compile(graphics::sources::kAmbientOcclusion, "main", "ps_4_0", {{"AO", level}});
        const int differ = PixelParity(enhanced ? "Faded ambient occlusion against stock" : "Ambient occlusion",
            Stock("2602bd1cd5cf5bb563d95e8ed8ae41cf"), occlusion.Get(), {{"TEXCOORD", 0, {0, 0, 0, 0}, {1, 1, 0, 0}}}, 1,
            {{0, Constants(occlusionGlobals)}, {5, Constants({0.01f, 0.2f, 0.6f, 0})}}, {{0, RandomTexture(0.0f, 1.0f)}});
        failures += enhanced ? differ == 0 : differ;
    }
    failures += SkyHorizon("1") + SkyHorizon("2");
    failures += SkyTint("1") + SkyTint("2");
    for (bool standard : {false, true})
    {
        const char* flag = standard ? "1" : "0";
        const auto waveBuffer = standard ? ComPtr<ID3D10Buffer>{} : Constants(waves);
        for (const char* level : {"1", "2"})
        {
            std::printf("  %s water level %s.\n", standard ? "Standard" : "NVIDIA", level);
            const auto pixel = Compile(graphics::sources::kWater, "main", "ps_4_0", {{"WATER", level}, {"STANDARD_GRID", flag}});
            failures += WaterDepthColour(globals, material, pixel.Get(), waveBuffer);
            failures += WaterWake(globals, material, pixel.Get(), waveBuffer);
            failures += WaterRain(globals, material, pixel.Get(), waveBuffer);
            if (level[0] == '2')
                failures += WaterReflection(globals, material, pixel.Get(), waveBuffer);
        }
        const auto distant = Compile(graphics::sources::kWater, "main", "ps_4_0",
            {{"WATER", "2"}, {"STANDARD_GRID", flag}, {"DISTANT_WATER", "1"}});
        failures += WaterDepthColour(globals, std::vector<float>(material.begin(), material.begin() + 12),
            distant.Get(), waveBuffer);
    }
    failures += TerrainParity(argc > 2 ? argv[2] : nullptr);
    failures += RoadParity();
    failures += RoadRepetition(argc > 2 ? argv[2] : nullptr);
    std::printf(failures ? "Parity failed.\n" : "Every translation matches the game's shaders.\n");
    return failures ? 1 : 0;
}
