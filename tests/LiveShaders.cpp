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

using Microsoft::WRL::ComPtr;

bool CheckLiveFilters(ID3D10Device* device)
{
    using namespace graphics;
    auto apply = [device](const SceneFilters& setting) {
        const auto deadline = GetTickCount64() + 30000;
        do
        {
            const auto result = UpdateSceneFilters(device, setting);
            if (result != FilterUpdate::Pending)
                return result == FilterUpdate::Applied;
            Sleep(5);
        } while (GetTickCount64() < deadline);
        return false;
    };
    SceneFilters vanilla{};
    vanilla.levels = true;
    auto enhanced = vanilla;
    enhanced.bokeh = 2;
    enhanced.fog = 3;
    enhanced.sharpening = 1.0f;
    if (!apply(vanilla) || !scene::resources || scene::resources->bokeh ||
        !apply(enhanced) || !scene::resources->bokeh || !scene::resources->fog || !scene::resources->sharpen)
        return false;
    auto subtle = enhanced;
    subtle.bokeh = 1;
    if (UpdateSceneFilters(device, subtle) != FilterUpdate::Pending || !apply(vanilla) ||
        scene::resources->bokeh || scene::resources->fog || scene::resources->sharpen)
        return false;
    return apply(subtle) && scene::resources->bokeh && scene::filters.bokeh == 1 && apply(vanilla);
}

int main()
{
    using namespace graphics;
    using namespace graphics::shaders;
    ComPtr<ID3D10Device1> device;
    if (FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_FEATURE_LEVEL_10_0,
            D3D10_1_SDK_VERSION, &device)))
        return 1;
    AtmosphereOverride gale;
    gale.windSpeed = 9.0f;
    gale.windDirection[0] = -1.0f;
    gale.windDirection[1] = 0.0f;
    sea.Update(0, {4.5f, {1.0f, 0.0f}, 0, 0});
    SetAtmosphereOverride(&gale, true);
    CurrentWeather(nullptr);
    if (!OceanConstants(device.Get()))
        return 10;
    ocean::Constants waves{};
    sea.Fill(waves);
    if (waves.wind[2] != 9.0f || waves.wind[0] != -1.0f || ConsumeSeaReset())
        return 11;
    SetAtmosphereOverride(nullptr, false);
    if (ConsumeSeaReset())
        return 12;
    if (!CheckLiveFilters(device.Get()))
        return 9;
    ShaderOptions options{};
    options.live = true;
    if (!InstallShaderSwaps(device.Get(), options, nullptr, [](const char* line) { std::puts(line); }))
        return 2;

    Checksum* pixels[]{&softCloudShader, &cirrusShader, &roadShader, &dirtRoadShader, &glowShader};
    Checksum* vertices[]{&precipitationShader, &glowVertexShader};
    ComPtr<ID3D10PixelShader> ps[std::size(pixels)];
    ComPtr<ID3D10VertexShader> vs[std::size(vertices)];
    const auto compile = [](Checksum& key, bool vertex, unsigned index) {
        char source[128];
        std::snprintf(source, sizeof(source), "float4 main(float4 p : POSITION) : %s { return p + %u; }",
            vertex ? "SV_Position" : "SV_Target", index + 1);
        ComPtr<ID3DBlob> code;
        if (CompileCode("test", vertex, source, "main", {}, code))
            std::memcpy(key.bytes, static_cast<BYTE*>(code->GetBufferPointer()) + 4, sizeof(key.bytes));
        return code;
    };
    for (unsigned i = 0; i < std::size(ps); ++i)
    {
        const auto code = compile(*pixels[i], false, i);
        if (!code || FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), &ps[i])))
            return 3;
    }
    for (unsigned i = 0; i < std::size(vs); ++i)
    {
        const auto code = compile(*vertices[i], true, i);
        if (!code || FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), &vs[i])))
            return 4;
    }

    // Exercise all combinations on the same game-owned shader objects.
    ComPtr<ID3D10PixelShader> soft;
    for (unsigned pass = 0; pass <= 24; ++pass)
    {
        const unsigned mask = pass % 24;
        options.hideClouds = (mask & 1) != 0;
        options.terrain = (mask & 2) != 0;
        options.precipitation = (mask & 4) != 0;
        options.glowEdge = static_cast<float>(mask / 8) * 0.5f;
        SetLiveShaderOptions(options);
        for (unsigned i = 0; i < std::size(vs); ++i)
        {
            device->VSSetShader(vs[i].Get());
            ComPtr<ID3D10VertexShader> bound;
            device->VSGetShader(&bound);
            const bool enhanced = i == 0 ? options.precipitation > 0 : options.glowEdge > 0;
            if (!bound || (bound.Get() != vs[i].Get()) != enhanced)
                return 5;
        }
        for (unsigned i = 0; i < std::size(ps); ++i)
        {
            device->PSSetShader(ps[i].Get());
            ComPtr<ID3D10PixelShader> bound;
            device->PSGetShader(&bound);
            const bool enhanced = i < 2 ? options.hideClouds : i < 4 ? options.terrain > 0 : options.glowEdge > 0;
            if (!bound || (bound.Get() != ps[i].Get()) != enhanced)
                return 6;
            if (i == 4 && options.glowEdge == 0.5f)
                soft = bound;
            if (i == 4 && options.glowEdge == 1.0f && bound.Get() == soft.Get())
                return 7;
        }
    }
    device->PSSetShader(soft.Get());
    ComPtr<ID3D10PixelShader> restored;
    device->PSGetShader(&restored);
    return restored.Get() == ps[4].Get() ? 0 : 8;
}
