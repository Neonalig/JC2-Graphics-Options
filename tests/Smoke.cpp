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
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using Image = std::vector<std::uint32_t>;

/// <summary>Draws the scene filters once on a WARP swap chain holding the image and returns the result.</summary>
/// <remarks>A view with a null depth gets an R32_FLOAT depth texture filled from depth.</remarks>
int RenderOnWarp(const graphics::SceneFilters& options, int width, int height, const Image& pixels,
                 const std::vector<float>* depth, graphics::View* view, Image& result)
{
    using Microsoft::WRL::ComPtr;
    const HWND window = CreateWindowExW(0, L"STATIC", L"Smoke", WS_POPUP, 0, 0, width, height, nullptr, nullptr, nullptr,
        nullptr);
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc = {static_cast<UINT>(width), static_cast<UINT>(height), {60, 1}, DXGI_FORMAT_R8G8B8A8_UNORM};
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    ComPtr<ID3D10Device1> device;
    ComPtr<IDXGISwapChain> chain;
    if (!window || FAILED(D3D10CreateDeviceAndSwapChain1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0,
            D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION, &desc, &chain, &device)))
        return 20;
    ComPtr<ID3D10Texture2D> back;
    chain->GetBuffer(0, IID_PPV_ARGS(&back));
    device->UpdateSubresource(back.Get(), 0, nullptr, pixels.data(), width * 4, 0);

    ComPtr<ID3D10Texture2D> depthTexture;
    ComPtr<ID3D10ShaderResourceView> depthView;
    if (view && depth)
    {
        D3D10_TEXTURE2D_DESC depthDesc{};
        depthDesc.Width = width;
        depthDesc.Height = height;
        depthDesc.MipLevels = depthDesc.ArraySize = 1;
        depthDesc.Format = DXGI_FORMAT_R32_FLOAT;
        depthDesc.SampleDesc.Count = 1;
        depthDesc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
        const D3D10_SUBRESOURCE_DATA data{depth->data(), static_cast<UINT>(width * 4), 0};
        if (FAILED(device->CreateTexture2D(&depthDesc, &data, &depthTexture)) ||
            FAILED(device->CreateShaderResourceView(depthTexture.Get(), nullptr, &depthView)))
            return 27;
        view->depth = depthView.Get();
    }

    using namespace graphics::scene;
    delete resources;
    resources = nullptr;
    graphics::scene::filters = options;
    frames = 0;
    loggedDepth = false;
    if (!Draw(device.Get(), back.Get(), view) || failed || frames != 1)
        return 21;

    D3D10_TEXTURE2D_DESC staging{};
    back->GetDesc(&staging);
    staging.Usage = D3D10_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture2D> readback;
    D3D10_MAPPED_TEXTURE2D mapped{};
    if (FAILED(device->CreateTexture2D(&staging, nullptr, &readback)))
        return 22;
    device->CopyResource(readback.Get(), back.Get());
    if (FAILED(readback->Map(0, D3D10_MAP_READ, 0, &mapped)))
        return 23;
    result.assign(static_cast<size_t>(width) * height, 0);
    for (int y = 0; y < height; ++y)
        std::memcpy(&result[static_cast<size_t>(y) * width], static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch,
            width * 4);
    readback->Unmap(0);
    if (view)
        view->depth = nullptr;
    delete resources;
    resources = nullptr;
    DestroyWindow(window);
    return 0;
}

std::uint8_t Channel(std::uint32_t pixel, int channel)
{
    return static_cast<std::uint8_t>(pixel >> (8 * channel));
}

// Runs the filters on a 64x64 pattern and returns row 32 and column 32 of the red channel.
int FilterOnWarp(const graphics::SceneFilters& options, std::uint32_t (*pattern)(int x, int y), std::vector<std::uint8_t>& row,
                 std::vector<std::uint8_t>& column)
{
    Image pixels(64 * 64), result;
    for (int i = 0; i < 64 * 64; ++i)
        pixels[i] = pattern(i % 64, i / 64);
    if (const int failure = RenderOnWarp(options, 64, 64, pixels, nullptr, nullptr, result))
        return failure;
    row.assign(64, 0);
    column.assign(64, 0);
    for (int i = 0; i < 64; ++i)
    {
        row[i] = Channel(result[32 * 64 + i], 0);
        column[i] = Channel(result[i * 64 + 32], 0);
    }
    return 0;
}

// A grey step sharpens: flat areas keep their value and the edge pixels move apart.
int SharpenOnWarp()
{
    std::vector<std::uint8_t> row, column;
    const auto step = [](int x, int) { return x < 32 ? 0xFF404040u : 0xFFC0C0C0u; };
    if (const int result = FilterOnWarp({0, 1.0f}, step, row, column))
        return result;
    if (row[8] != 0x40 || row[50] != 0xC0 || row[31] >= 0x40 || row[32] <= 0xC0)
        return 24;
    return 0;
}

// A shallow black and white staircase gains intermediate values along its edge and keeps flat areas.
int FxaaOnWarp(int quality)
{
    std::vector<std::uint8_t> row, column;
    const auto stairs = [](int x, int y) { return y * 4 > x + 96 ? 0xFFFFFFFFu : 0xFF000000u; };
    if (const int result = FilterOnWarp({quality, 0.0f}, stairs, row, column))
        return result;
    // Column 32 changes from black to white below row 32.
    int blended = 0;
    for (int y = 28; y < 36; ++y)
        blended += column[y] > 0x10 && column[y] < 0xF0;
    if (column[4] != 0 || column[60] != 0xFF || blended == 0)
        return 26;
    return 0;
}

// SMAA turns the same staircase's steps into a ramp and leaves the flat areas alone.
int SmaaOnWarp()
{
    std::vector<std::uint8_t> row, column;
    const auto stairs = [](int x, int y) { return y * 4 > x + 96 ? 0xFFFFFFFFu : 0xFF000000u; };
    if (const int result = FilterOnWarp({3, 0.0f}, stairs, row, column))
        return result;
    int blended = 0;
    for (int y = 28; y < 36; ++y)
        blended += column[y] > 0x10 && column[y] < 0xF0;
    if (column[4] != 0 || column[60] != 0xFF || blended == 0)
        return 96;
    return 0;
}

/// <summary>A level camera 200 m above the sea at the origin, looking north with a 60 degree vertical view.</summary>
graphics::View TestView(int width, int height)
{
    graphics::View view;
    view.right[0] = view.up[1] = view.back[2] = 1.0f;
    view.origin[1] = graphics::kSeaLevel + 200.0f;
    const float yScale = 1.0f / std::tan(0.5236f), nearPlane = 0.5f, farPlane = 20000.0f;
    view.projection[0] = yScale * height / width;
    view.projection[5] = yScale;
    view.projection[10] = farPlane / (nearPlane - farPlane);
    view.projection[11] = -1.0f;
    view.projection[14] = nearPlane * farPlane / (nearPlane - farPlane);
    const float sun[3] = {0.25f, 0.2f, -1.0f};
    const float length = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
    for (int i = 0; i < 3; ++i)
        view.sun[i] = sun[i] / length;
    view.sunColor[0] = 1.0f;
    view.sunColor[1] = 0.95f;
    view.sunColor[2] = 0.85f;
    view.hasSun = true;
    return view;
}

std::uint32_t Pack(float r, float g, float b)
{
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return 0xFF000000u | byte(r) | byte(g) << 8 | byte(b) << 16;
}

/// <summary>Draws a sky with a sun, a green plain at sea level and a dark tower in front of the sun.</summary>
void TestScene(const graphics::View& view, int width, int height, Image& pixels, std::vector<float>& depth)
{
    pixels.assign(static_cast<size_t>(width) * height, 0);
    // Linear depth as the game writes it: the distance along the camera axis, the far plane for the sky.
    depth.assign(static_cast<size_t>(width) * height, std::fabs(graphics::ViewDepth(view.projection, 1.0f)));
    const auto& p = view.projection;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const float u = (x + 0.5f) / width, v = (y + 0.5f) / height;
            const float ndcX = u * 2.0f - 1.0f, ndcY = 1.0f - v * 2.0f;
            float ray[3] = {ndcX / p[0], ndcY / p[5], -1.0f};
            const float length = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1] + 1.0f);
            for (auto& component : ray)
                component /= length;
            const size_t i = static_cast<size_t>(y) * width + x;
            const float toSun = ray[0] * view.sun[0] + ray[1] * view.sun[1] + ray[2] * view.sun[2];
            const bool tower = u > 0.6f && u < 0.66f && v > 0.25f && v < 0.5f;
            const float ground = ray[1] < 0.0f ? (view.origin[1] - graphics::kSeaLevel) / -ray[1] : 1e9f;
            if (tower || ground < 15000.0f)
            {
                const float distance = tower ? 3000.0f : ground;
                depth[i] = -ray[2] * distance;
                const bool check = (static_cast<int>(x / 8) + static_cast<int>(y / 8)) % 2 == 0;
                pixels[i] = tower ? Pack(0.1f, 0.1f, 0.12f) : Pack(0.22f, check ? 0.36f : 0.32f, 0.18f);
                continue;
            }
            const float horizon = 1.0f - std::clamp(ray[1] * 3.0f, 0.0f, 1.0f);
            const float glow = std::pow(std::max(toSun, 0.0f), 64.0f);
            pixels[i] = Pack(0.42f + 0.3f * horizon + glow, 0.58f + 0.22f * horizon + glow, 0.8f + 0.08f * horizon + glow);
        }
}

void WriteBitmap(const std::string& path, int width, int height, const Image& pixels)
{
    std::ofstream file(path, std::ios::binary);
    const std::uint32_t row = (width * 3 + 3) & ~3u, size = 54 + row * height;
    const std::uint8_t header[54] = {'B', 'M', static_cast<std::uint8_t>(size), static_cast<std::uint8_t>(size >> 8),
        static_cast<std::uint8_t>(size >> 16), 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
        static_cast<std::uint8_t>(width), static_cast<std::uint8_t>(width >> 8), 0, 0,
        static_cast<std::uint8_t>(height), static_cast<std::uint8_t>(height >> 8), 0, 0, 1, 0, 24};
    file.write(reinterpret_cast<const char*>(header), sizeof(header));
    std::vector<char> line(row, 0);
    for (int y = height - 1; y >= 0; --y)
    {
        for (int x = 0; x < width; ++x)
        {
            const auto pixel = pixels[static_cast<size_t>(y) * width + x];
            line[x * 3] = static_cast<char>(Channel(pixel, 2));
            line[x * 3 + 1] = static_cast<char>(Channel(pixel, 1));
            line[x * 3 + 2] = static_cast<char>(Channel(pixel, 0));
        }
        file.write(line.data(), row);
    }
}

int Brightness(std::uint32_t pixel)
{
    return Channel(pixel, 0) + Channel(pixel, 1) + Channel(pixel, 2);
}

// Fog lightens distant ground towards the horizon sky, more far away than near, and barely changes the high sky.
// Sun shafts brighten the ground below the sun, except in the shadow of the tower, and leave the far corner alone.
// Clouds cover part of the sky. A dump folder receives each image.
int AtmosphereOnWarp(const char* dump)
{
    constexpr int width = 320, height = 180;
    auto view = TestView(width, height);
    Image pixels, plain, fogged, shafted, clouded;
    std::vector<float> depth;
    TestScene(view, width, height, pixels, depth);
    if (const int failure = RenderOnWarp({}, width, height, pixels, &depth, &view, plain))
        return failure;
    graphics::SceneFilters fog{};
    fog.fog = 2;
    if (const int failure = RenderOnWarp(fog, width, height, pixels, &depth, &view, fogged))
        return failure;
    graphics::SceneFilters shafts{};
    shafts.sunShafts = 3;
    if (const int failure = RenderOnWarp(shafts, width, height, pixels, &depth, &view, shafted))
        return failure;
    graphics::SceneFilters cloudy{};
    cloudy.clouds = 2;
    graphics::SetCloudClock(0.0f);
    if (const int failure = RenderOnWarp(cloudy, width, height, pixels, &depth, &view, clouded))
        return failure;
    if (dump)
    {
        WriteBitmap(std::string(dump) + "/clouds.bmp", width, height, clouded);
        WriteBitmap(std::string(dump) + "/plain.bmp", width, height, plain);
        WriteBitmap(std::string(dump) + "/fog.bmp", width, height, fogged);
        WriteBitmap(std::string(dump) + "/shafts.bmp", width, height, shafted);
    }
    const auto at = [&](const Image& image, int x, int y) { return image[static_cast<size_t>(y) * width + x]; };
    const int farGain = Brightness(at(fogged, 20, height / 2 + 8)) - Brightness(at(plain, 20, height / 2 + 8));
    const int nearGain = Brightness(at(fogged, 20, height - 2)) - Brightness(at(plain, 20, height - 2));
    const int skyChange = std::abs(Brightness(at(fogged, 20, 10)) - Brightness(at(plain, 20, 10)));
    std::printf("Fog gain: far ground %d, near ground %d, high sky %d.\n", farGain, nearGain, skyChange);
    if (plain != pixels || skyChange >= farGain / 4 || farGain < 40 || nearGain < 0 || nearGain >= farGain / 4)
        return 30;
    const auto constants = graphics::MakeAtmosphere(view, shafts, width, height, width, height);
    const int sunX = static_cast<int>(constants.sunScreen[0] * width), sunY = static_cast<int>(constants.sunScreen[1] * height);
    const auto gain = [&](int x, int y) { return Brightness(at(shafted, x, y)) - Brightness(at(plain, x, y)); };
    // The tower in front of the sun leaves a dark streak on the lit ground below it.
    const int lit = gain(sunX - 30, sunY + 50), shadow = gain(sunX, sunY + 62), corner = gain(2, height - 2);
    if (lit < 20 || shadow > lit / 4 || corner > 3)
        return 31;
    // Clouds cover part of the sky and leave the ground below the layer alone.
    int changed = 0;
    for (int x = 0; x < width; x += 4)
        changed += at(clouded, x, 20) != at(plain, x, 20);
    if (changed < width / 32 || changed > width / 4 - width / 32 || at(clouded, 20, height - 2) != at(plain, 20, height - 2))
        return 36;
    return 0;
}

/// <summary>Returns the share of an upward view that the clouds visibly change at a weather coverage and level.</summary>
float CloudShare(int level, float coverage, float seconds, const char* dump)
{
    constexpr int width = 160, height = 90;
    auto view = TestView(width, height);
    // Pitched 35 degrees up from 100 m above the sea.
    const float pitch = 0.61f, c = std::cos(pitch), s = std::sin(pitch);
    view.up[1] = c;
    view.up[2] = s;
    view.back[1] = -s;
    view.back[2] = c;
    view.origin[1] = graphics::kSeaLevel + 100.0f;
    Image pixels(static_cast<size_t>(width) * height, Pack(0.3f, 0.5f, 0.85f)), result;
    std::vector<float> depth(pixels.size(), std::fabs(graphics::ViewDepth(view.projection, 1.0f)));
    graphics::SceneFilters filters{};
    filters.clouds = level;
    graphics::AtmosphereOverride weather;
    weather.cloudCoverage = coverage;
    graphics::SetAtmosphereOverride(&weather, true);
    graphics::SetCloudClock(seconds);
    const int failure = RenderOnWarp(filters, width, height, pixels, &depth, &view, result);
    graphics::SetAtmosphereOverride(nullptr, true);
    if (failure)
        return -1.0f;
    if (dump)
        WriteBitmap(std::string(dump) + "/clouds-" + std::to_string(level) + "-" + std::to_string(static_cast<int>(coverage * 100)) +
            ".bmp", width, height, result);
    int changed = 0;
    for (size_t i = 0; i < pixels.size(); ++i)
    {
        int difference = 0;
        for (int channel = 0; channel < 3; ++channel)
            difference += std::abs(Channel(result[i], channel) - Channel(pixels[i], channel));
        changed += difference > 60;
    }
    return static_cast<float>(changed) / pixels.size();
}

// Every cloud level shows clearly visible clouds at the weather interface's middle coverage, more with each level and
// with more coverage, and a clear sky at none.
int CloudCoverageOnWarp(const char* dump)
{
    float share[4][3]{};
    const float coverages[3] = {0.2f, 0.5f, 0.9f};
    for (int level = 1; level <= 3; ++level)
        for (int i = 0; i < 3; ++i)
        {
            share[level][i] = 0.0f;
            for (float seconds : {0.0f, 400.0f, 900.0f})
                share[level][i] += CloudShare(level, coverages[i], seconds, seconds == 0.0f ? dump : nullptr) / 3.0f;
            std::printf("Clouds level %d at coverage %.1f cover %.0f%% of an upward view.\n", level, coverages[i],
                share[level][i] * 100.0f);
        }
    const float none = CloudShare(3, 0.0f, 0.0f, nullptr);
    for (int level = 1; level <= 3; ++level)
        if (share[level][1] < 0.2f || share[level][0] >= share[level][1] || share[level][1] >= share[level][2])
            return 44;
    if (share[1][1] >= share[2][1] || share[2][1] >= share[3][1] || share[2][2] < 0.6f || none > 0.02f)
        return 45;
    return 0;
}

// A source moving at 8 m/s leaves a trail of timed samples; a stationary one leaves no speed, and one out of the water
// ages out.
int WakeTrail()
{
    using namespace graphics::wake;
    Trail moving;
    for (int frame = 0; frame <= 240; ++frame)
    {
        const double time = frame / 60.0;
        moving.Update(time, true, 100.0f + 8.0f * static_cast<float>(time), 50.0f, 1.6f);
    }
    Constants constants;
    moving.Fill(4.0, constants);
    const float count = constants.terms[0];
    const float tail = constants.trail[static_cast<int>(count) - 1][2];
    std::printf("Wake trail: %.0f samples, newest at %.1f m going %.2f m/s, oldest %.2f s old, reach %.0f m.\n", count,
        constants.trail[0][0], constants.trail[0][3], tail, constants.terms[2]);
    if (count < 12 || std::fabs(constants.trail[0][0] - 132.0f) > 0.01f || std::fabs(constants.trail[1][3] - 8.0f) > 0.1f ||
        tail > constants.terms[3] || constants.terms[1] != 1.6f || constants.terms[2] < 30.0f)
        return 50;
    Trail still;
    for (int frame = 0; frame <= 240; ++frame)
        still.Update(frame / 60.0, true, 100.0f, 50.0f, 1.6f);
    still.Fill(4.0, constants);
    for (int i = 0; i < static_cast<int>(constants.terms[0]); ++i)
        if (constants.trail[i][3] != 0.0f)
            return 51;
    moving.Update(4.1, false, 0.0f, 0.0f, 0.0f);
    moving.Fill(20.0, constants);
    if (constants.terms[0] != 0.0f)
        return 52;
    // A teleport restarts the trail.
    moving.Update(30.0, true, 0.0f, 0.0f, 1.6f);
    moving.Update(30.3, true, 5000.0f, 0.0f, 1.6f);
    moving.Fill(30.3, constants);
    return constants.terms[0] == 0.0f ? 0 : 53;
}

// Bounce light brightens the nearest ground with the colour around it and leaves the sky alone.
int BounceOnWarp(const char* dump)
{
    constexpr int width = 320, height = 180;
    auto view = TestView(width, height);
    view.origin[1] = graphics::kSeaLevel + 20.0f;
    Image pixels, plain, bounced;
    std::vector<float> depth;
    TestScene(view, width, height, pixels, depth);
    if (const int failure = RenderOnWarp({}, width, height, pixels, &depth, &view, plain))
        return failure;
    graphics::SceneFilters bounce{};
    bounce.bounce = 2;
    if (const int failure = RenderOnWarp(bounce, width, height, pixels, &depth, &view, bounced))
        return failure;
    if (dump)
        WriteBitmap(std::string(dump) + "/bounce.bmp", width, height, bounced);
    const auto at = [&](const Image& image, int x, int y) { return image[static_cast<size_t>(y) * width + x]; };
    int nearGain = 0;
    for (size_t i = 0; i < plain.size(); ++i)
        nearGain = std::max(nearGain, Brightness(bounced[i]) - Brightness(plain[i]));
    const bool skyKept = at(bounced, 20, 10) == at(plain, 20, 10);
    std::printf("Bounce light: ground gains up to %d, sky %s.\n", nearGain, skyKept ? "unchanged" : "changed");
    return nearGain > 3 && skyKept ? 0 : 49;
}

// From a hill 60 m above the sea, as in the tour's first capture, a pale horizon sky over a saturated blue sea shows a
// band without the filters. Height Fog on a clear day softens the band but keeps the sea 10 km out blue, and the near sea
// stays blue.
int HorizonOnWarp(const char* dump)
{
    constexpr int width = 240, height = 720;
    auto view = TestView(width, height);
    view.origin[1] = graphics::kSeaLevel + 60.0f;
    const float yScale = view.projection[5], nearPlane = 0.5f, farPlane = 50000.0f;
    view.projection[10] = farPlane / (nearPlane - farPlane);
    view.projection[14] = nearPlane * farPlane / (nearPlane - farPlane);
    Image pixels(static_cast<size_t>(width) * height);
    std::vector<float> depth(pixels.size(), farPlane);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const float ndcY = 1.0f - (y + 0.5f) / height * 2.0f, rayY = ndcY / yScale;
            const size_t i = static_cast<size_t>(y) * width + x;
            if (rayY >= 0.0f)
            {
                const float t = std::min(rayY * 6.0f, 1.0f);
                pixels[i] = Pack(0.82f - 0.6f * t, 0.93f - 0.5f * t, 1.0f - 0.2f * t);
                continue;
            }
            depth[i] = std::min(60.0f / -rayY, 45000.0f);
            pixels[i] = Pack(0.1f, 0.55f, 0.9f);
        }
    Image plain, fogged;
    if (const int failure = RenderOnWarp({}, width, height, pixels, &depth, &view, plain))
        return failure;
    graphics::SceneFilters fog{};
    fog.fog = 2;
    if (const int failure = RenderOnWarp(fog, width, height, pixels, &depth, &view, fogged))
        return failure;
    if (dump)
        WriteBitmap(std::string(dump) + "/horizon.bmp", width, height, fogged);
    const auto difference = [&](const Image& image, int a, int b) {
        int sum = 0;
        for (int channel = 0; channel < 3; ++channel)
            sum += std::abs(Channel(image[static_cast<size_t>(a) * width + width / 2], channel) -
                Channel(image[static_cast<size_t>(b) * width + width / 2], channel));
        return sum;
    };
    const int above = height / 2 - 3, below = height / 2 + 3;
    const int bandBefore = difference(plain, above, below), bandAfter = difference(fogged, above, below);
    const int nearSea = difference(fogged, height - 2, above);
    std::printf("Horizon step: %d without filters, %d with Height Fog; near sea differs from the sky by %d.\n", bandBefore,
        bandAfter, nearSea);
    return bandBefore > 200 && bandAfter < bandBefore && bandAfter * 3 > bandBefore && nearSea > 150 ? 0 : 48;
}

// A glow quad of radius 2 m, 4 m from the camera, keeps full brightness where a wall sits 5 cm behind it and fades to
// half where a ledge stands 1.5 m in front of it. Stand-in stock shaders take the checksums of the game's glow and
// linear depth shaders.
int SoftGlowOnWarp()
{
    using Microsoft::WRL::ComPtr;
    constexpr UINT width = 64, height = 64;
    ComPtr<ID3D10Device1> device;
    if (FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_FEATURE_LEVEL_10_0,
            D3D10_1_SDK_VERSION, &device)))
        return 60;
    const char source[] = R"(
struct Vertex { float4 position : SV_Position; float3 texcoord : TEXCOORD0; float4 color : COLOR0; };
Vertex GlowVsMain(float3 position : POSITION, float4 texcoord : TEXCOORD0, float4 color : COLOR0)
{
    Vertex v;
    v.position = float4(position, 1.0);
    v.texcoord = texcoord.xyz;
    v.color = color;
    return v;
}
float4 FullMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0);
}
float4 GlowMain(Vertex v) : SV_Target { return v.color; }
float DepthMain(float4 position : SV_Position) : SV_Target { return position.x < 32.0 ? 4.05 : 2.5; }
)";
    const auto compile = [&](const char* entry, const char* profile) {
        ComPtr<ID3DBlob> code;
        D3DCompile(source, sizeof(source) - 1, "SoftGlowTest", nullptr, nullptr, entry, profile, 0, 0, &code, nullptr);
        return code;
    };
    const auto glowVsCode = compile("GlowVsMain", "vs_4_0"), fullCode = compile("FullMain", "vs_4_0"),
        glowCode = compile("GlowMain", "ps_4_0"), depthCode = compile("DepthMain", "ps_4_0");
    if (!glowVsCode || !fullCode || !glowCode || !depthCode)
        return 61;
    std::memcpy(graphics::shaders::glowShader.bytes, static_cast<BYTE*>(glowCode->GetBufferPointer()) + 4, 16);
    std::memcpy(graphics::shaders::glowVertexShader.bytes, static_cast<BYTE*>(glowVsCode->GetBufferPointer()) + 4, 16);
    std::memcpy(graphics::shaders::linearDepthShader.bytes, static_cast<BYTE*>(depthCode->GetBufferPointer()) + 4, 16);
    if (!graphics::InstallShaderSwaps(device.Get(), {0.5f, 0, 0, false}, nullptr,
            [](const char* line) { std::printf("  %s\n", line); }))
        return 62;
    ComPtr<ID3D10VertexShader> full, glowVs;
    ComPtr<ID3D10PixelShader> glow, depth;
    device->CreateVertexShader(fullCode->GetBufferPointer(), fullCode->GetBufferSize(), &full);
    device->CreateVertexShader(glowVsCode->GetBufferPointer(), glowVsCode->GetBufferSize(), &glowVs);
    device->CreatePixelShader(depthCode->GetBufferPointer(), depthCode->GetBufferSize(), &depth);
    device->CreatePixelShader(glowCode->GetBufferPointer(), glowCode->GetBufferSize(), &glow);
    if (!full || !glowVs || !depth || !glow || glow.Get() != graphics::shaders::glowPs ||
        glowVs.Get() != graphics::shaders::glowVs || depth.Get() != graphics::shaders::depthPs)
        return 63;

    const auto target = [&](UINT w, UINT h, DXGI_FORMAT format, ComPtr<ID3D10Texture2D>& texture,
                            ComPtr<ID3D10RenderTargetView>& view) {
        D3D10_TEXTURE2D_DESC desc{w, h, 1, 1, format, {1, 0}, D3D10_USAGE_DEFAULT,
            D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE, 0, 0};
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)) &&
            SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &view));
    };
    ComPtr<ID3D10Texture2D> depthTexture, halfTexture, colourTexture, white;
    ComPtr<ID3D10RenderTargetView> depthTarget, halfTarget, colourTarget;
    if (!target(width, height, DXGI_FORMAT_R32_FLOAT, depthTexture, depthTarget) ||
        !target(width / 2, height / 2, DXGI_FORMAT_R32_FLOAT, halfTexture, halfTarget) ||
        !target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, colourTexture, colourTarget))
        return 64;
    const UINT whitePixel = 0xFFFFFFFF;
    const D3D10_TEXTURE2D_DESC whiteDesc{1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE, 0, 0};
    const D3D10_SUBRESOURCE_DATA whiteData{&whitePixel, 4, 4};
    ComPtr<ID3D10ShaderResourceView> whiteView;
    // Camera at the origin looking down +z with a 90 degree view, near 0.5 m and far 1,000 m.
    const float a = 1000.0f / 999.5f, b = -0.5f * 1000.0f / 999.5f;
    float vertexGlobals[56]{};
    vertexGlobals[0] = vertexGlobals[5] = 1.0f;
    vertexGlobals[10] = a;
    vertexGlobals[11] = 1.0f;
    vertexGlobals[14] = b;
    const float instance[20]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 4, 1, 1, 1, 1, 1};
    const float billboard[8]{1, 0, 0, 0, 0, 1, 0, 0};
    const float pixelGlobals[56]{};
    ComPtr<ID3D10Buffer> buffers[4], vertices;
    const auto constants = [&](const float* data, UINT bytes, ComPtr<ID3D10Buffer>& buffer) {
        const D3D10_BUFFER_DESC desc{bytes, D3D10_USAGE_DEFAULT, D3D10_BIND_CONSTANT_BUFFER, 0, 0};
        const D3D10_SUBRESOURCE_DATA init{data, 0, 0};
        return SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
    };
    // Six corners of a quad at the instance origin: position, texcoord with the size in z, colour.
    float quad[6 * 11]{};
    const float corners[6][2]{{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
    for (int i = 0; i < 6; ++i)
    {
        float* v = quad + i * 11;
        v[3] = corners[i][0];
        v[4] = corners[i][1];
        v[5] = 4.0f / 32.0f;
        v[7] = v[8] = v[9] = v[10] = 1.0f;
    }
    const D3D10_BUFFER_DESC quadDesc{sizeof(quad), D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA quadData{quad, 0, 0};
    const D3D10_INPUT_ELEMENT_DESC elements[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 28, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    ComPtr<ID3D10InputLayout> layout;
    D3D10_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D10_FILL_SOLID;
    rasterDesc.CullMode = D3D10_CULL_NONE;
    rasterDesc.DepthClipEnable = TRUE;
    ComPtr<ID3D10RasterizerState> raster;
    if (FAILED(device->CreateTexture2D(&whiteDesc, &whiteData, &white)) ||
        FAILED(device->CreateShaderResourceView(white.Get(), nullptr, &whiteView)) ||
        !constants(vertexGlobals, sizeof(vertexGlobals), buffers[0]) || !constants(instance, sizeof(instance), buffers[1]) ||
        !constants(billboard, sizeof(billboard), buffers[2]) || !constants(pixelGlobals, sizeof(pixelGlobals), buffers[3]) ||
        FAILED(device->CreateBuffer(&quadDesc, &quadData, &vertices)) ||
        FAILED(device->CreateInputLayout(elements, 3, glowVsCode->GetBufferPointer(), glowVsCode->GetBufferSize(), &layout)) ||
        FAILED(device->CreateRasterizerState(&rasterDesc, &raster)))
        return 65;

    const D3D10_VIEWPORT viewport{0, 0, width, height, 0.0f, 1.0f};
    device->RSSetViewports(1, &viewport);
    device->RSSetState(raster.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(full.Get());
    device->PSSetShader(depth.Get());
    ID3D10RenderTargetView* view = depthTarget.Get();
    device->OMSetRenderTargets(1, &view, nullptr);
    device->Draw(3, 0);
    // The game's next pass binds a half size R32_FLOAT target before setting its own shader.
    view = halfTarget.Get();
    device->OMSetRenderTargets(1, &view, nullptr);
    device->PSSetShader(nullptr);

    view = colourTarget.Get();
    device->OMSetRenderTargets(1, &view, nullptr);
    const float black[4]{};
    device->ClearRenderTargetView(colourTarget.Get(), black);
    ID3D10ShaderResourceView* image = whiteView.Get();
    device->PSSetShaderResources(0, 1, &image);
    ID3D10Buffer* vertexBuffers[3]{buffers[0].Get(), buffers[1].Get(), buffers[2].Get()};
    device->VSSetConstantBuffers(0, 3, vertexBuffers);
    ID3D10Buffer* pixelBuffer = buffers[3].Get();
    device->PSSetConstantBuffers(0, 1, &pixelBuffer);
    const UINT stride = 44, offset = 0;
    ID3D10Buffer* vertexBuffer = vertices.Get();
    device->IASetVertexBuffers(0, 1, &vertexBuffer, &stride, &offset);
    device->IASetInputLayout(layout.Get());
    device->VSSetShader(glowVs.Get());
    device->PSSetShader(glow.Get());
    device->Draw(6, 0);

    D3D10_TEXTURE2D_DESC staging{};
    colourTexture->GetDesc(&staging);
    staging.Usage = D3D10_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture2D> readback;
    D3D10_MAPPED_TEXTURE2D mapped{};
    if (FAILED(device->CreateTexture2D(&staging, nullptr, &readback)))
        return 66;
    device->CopyResource(readback.Get(), colourTexture.Get());
    if (FAILED(readback->Map(0, D3D10_MAP_READ, 0, &mapped)))
        return 66;
    const auto* row = static_cast<const BYTE*>(mapped.pData) + 32 * mapped.RowPitch;
    const int wallRed = row[24 * 4], wallAlpha = row[24 * 4 + 3], ledgeRed = row[40 * 4], outside = row[4 * 4];
    readback->Unmap(0);
    std::printf("  Soft glow: wall %d, alpha %d, ledge %d, outside %d.\n", wallRed, wallAlpha, ledgeRed, outside);
    if (wallRed < 252 || std::abs(wallAlpha - 64) > 2 || std::abs(ledgeRed - 128) > 4 || outside != 0)
        return 67;
    return 0;
}

/// <summary>Draws through the hooked device the way the game draws its water: the water vertex shader created twice and
/// the first one bound. The pack textures must load from the Base folder, reach the draw and be put back after it.</summary>
int WaterBindOnWarp()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D10Device1> device;
    if (FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_FEATURE_LEVEL_10_0,
            D3D10_1_SDK_VERSION, &device)))
        return 90;
    const char source[] = R"(
float4 StockVs(float4 position : POSITION) : SV_Position { return position; }
float4 StockPs() : SV_Target { return 1.0; }
)";
    ComPtr<ID3DBlob> vertexCode, pixelCode;
    if (FAILED(D3DCompile(source, sizeof(source) - 1, "WaterBindTest", nullptr, nullptr, "StockVs", "vs_4_0", 0, 0,
            &vertexCode, nullptr)) ||
        FAILED(D3DCompile(source, sizeof(source) - 1, "WaterBindTest", nullptr, nullptr, "StockPs", "ps_4_0", 0, 0,
            &pixelCode, nullptr)))
        return 91;
    std::memcpy(graphics::shaders::waterVertexShader.bytes, static_cast<BYTE*>(vertexCode->GetBufferPointer()) + 4, 16);
    std::memcpy(graphics::shaders::waterShader.bytes, static_cast<BYTE*>(pixelCode->GetBufferPointer()) + 4, 16);
    static std::vector<std::string> lines;
    const auto log = [](const char* line) {
        std::printf("  %s\n", line);
        lines.emplace_back(line);
    };
    if (!graphics::InstallShaderSwaps(device.Get(), {0.0f, 2, 0, false}, nullptr, log))
        return 92;
    graphics::water::baseFolder = WATER_TEXTURES_BASE;
    ComPtr<ID3D10VertexShader> first, second;
    ComPtr<ID3D10PixelShader> pixel;
    device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &first);
    device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &second);
    device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), &pixel);
    if (!first || !second || !pixel || graphics::shaders::waterVs.size() != 2 || graphics::shaders::waterPs.size() != 1)
        return 93;
    device->VSSetShader(first.Get());
    device->PSSetShader(pixel.Get());
    device->Draw(0, 0);
    ComPtr<ID3D10ShaderResourceView> after;
    device->PSGetShaderResources(graphics::water::kFirstSlot, 1, &after);
    const auto has = [](const std::string& text) {
        for (const auto& line : lines)
            if (line.find(text) != std::string::npos)
                return true;
        return false;
    };
    const std::string bound = "Bound " + std::to_string(graphics::water::kCount) + " of ";
    if (!has("Drawing the water with vertex shader 1 of 2") || !has("Loaded the Base water textures.") ||
        !has(bound) || !has("normal_detail_a.dds: BC5"))
        return 94;
    if (after)
        return 95;
    return 0;
}

// The sun projects above the centre of a level camera looking towards it, and depth values convert back to distance.
int AtmosphereMaths()
{
    auto view = TestView(160, 90);
    graphics::SceneFilters filters{};
    filters.sunShafts = 1;
    const auto constants = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    if (std::fabs(constants.sunScreen[3] - 160.0f / 90.0f) > 1e-4f || constants.sunScreen[0] <= 0.5f ||
        constants.sunScreen[1] >= 0.5f || constants.sunScreen[2] != 1.0f || constants.sun[3] != 1.0f)
        return 32;
    const float viewZ = -100.0f;
    const auto& p = view.projection;
    const float depth = (viewZ * p[10] + p[14]) / (viewZ * p[11] + p[15]);
    if (std::fabs(graphics::ViewDepth(p, depth) - viewZ) > 0.05f || std::fabs(graphics::ViewDepth(p, 0.0f) + 0.5f) > 1e-3f)
        return 33;
    // The sun behind the camera or below the horizon draws no shafts.
    for (auto& component : view.sun)
        component = -component;
    const auto behind = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    if (behind.sunScreen[2] != 0.0f || behind.sun[3] != 0.0f)
        return 34;
    // Rain triples the fog density and pushes cloud coverage towards overcast. Less scales the weather's coverage.
    filters.fog = 2;
    filters.clouds = 2;
    const auto dry = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    view.precipitation = 1.0f;
    const auto wet = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    if (std::fabs(wet.fog[0] - 3.0f * dry.fog[0]) > 1e-9f || std::fabs(dry.clouds[2] - 0.5f) > 1e-6f || std::fabs(wet.clouds[2] - 0.9f) > 1e-6f ||
        wet.clouds[0] >= wet.clouds[1])
        return 37;
    filters.clouds = 1;
    const auto less = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    filters.clouds = 0;
    const auto off = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f);
    if (!(less.clouds[2] < wet.clouds[2]) || off.clouds[2] != 0.0f)
        return 38;
    // A weather override scales the fog, sets the coverage and tints; defaults and a null override change nothing.
    filters.clouds = 2;
    graphics::AtmosphereOverride weather;
    const auto plain = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f, 0.0f, weather);
    weather.fogDensity = 2.0f;
    weather.cloudCoverage = 0.25f;
    weather.fogColor[0] = 1.0f;
    weather.fogColorWeight = 0.5f;
    const auto stormy = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f, 0.0f, weather);
    if (plain.fog[0] != wet.fog[0] || plain.clouds[2] != wet.clouds[2] || plain.tint[3] != 0.0f ||
        std::fabs(stormy.fog[0] - 2.0f * wet.fog[0]) > 1e-9f || std::fabs(stormy.clouds[2] - 0.25f) > 1e-6f ||
        stormy.tint[0] != 1.0f || stormy.tint[3] != 0.5f)
        return 39;
    graphics::AtmosphereOverride wildWeather;
    wildWeather.fogDensity = 1e9f;
    wildWeather.haze = std::nanf("");
    wildWeather.fogColorWeight = -3.0f;
    graphics::SetAtmosphereOverride(&wildWeather);
    const auto clamped = graphics::CurrentAtmosphereOverride();
    graphics::SetAtmosphereOverride(nullptr, true);
    const auto restored = graphics::CurrentAtmosphereOverride();
    if (clamped.fogDensity != 50.0f || clamped.haze != 1.0f || clamped.fogColorWeight != 0.0f ||
        restored.fogDensity != 1.0f || restored.cloudCoverage >= 0.0f || restored.haze != 1.0f)
        return 40;
    // The export takes V1 and V2 by size. V2's fog height scales the fog scale height; V1 keeps it stock.
    GraphicsOptionsAtmosphereV2 low{sizeof(low), 20.0f, {0.7f, 0.7f, 0.7f}, 0.5f, 0.5f, 1.0f, 0.25f};
    GraphicsOptionsAtmosphereV1 plainV1{sizeof(plainV1), 1.0f, {0, 0, 0}, 0.0f, -1.0f, 1.0f};
    GraphicsOptionsAtmosphereV1 broken{sizeof(plainV1) + 2, 1.0f, {0, 0, 0}, 0.0f, -1.0f, 1.0f};
    if (!GraphicsOptionsSetAtmosphere(reinterpret_cast<const GraphicsOptionsAtmosphereV1*>(&low)))
        return 46;
    const auto lowFog = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f, 0.0f,
        graphics::CurrentAtmosphereOverride());
    if (!GraphicsOptionsSetAtmosphere(&plainV1) || GraphicsOptionsSetAtmosphere(&broken))
        return 46;
    const auto v1Fog = graphics::MakeAtmosphere(view, filters, 160.0f, 90.0f, 160.0f, 90.0f, 0.0f,
        graphics::CurrentAtmosphereOverride());
    GraphicsOptionsSetAtmosphere(nullptr);
    if (std::fabs(lowFog.fog[1] - 4.0f * v1Fog.fog[1]) > 1e-7f || std::fabs(lowFog.fog[0] - 20.0f * v1Fog.fog[0]) > 1e-9f ||
        v1Fog.fog[1] != wet.fog[1])
        return 47;
    graphics::Options wild;
    wild.fog = 4;
    wild.clouds = 9;
    wild.sunShafts = -1;
    if (graphics::Sanitized(wild).fog || graphics::Sanitized(wild).sunShafts || graphics::Sanitized(wild).clouds)
        return 35;
    return 0;
}

// Render scale and HDR settings stay in range, map from the INI and never become launch options.
int DisplayOptions()
{
    graphics::Options wild;
    wild.renderScale = 10;
    wild.hdrPaperWhite = 9999;
    wild.hdrPeak = -5;
    wild.hdr = 7;
    wild.hdrContrast = 10;
    wild.hdrSaturation = 900;
    wild.hdrHighlights = -1;
    const auto safe = graphics::Sanitized(wild);
    if (safe.renderScale != 100 || safe.hdrPaperWhite != 0 || safe.hdrPeak != 0 || safe.hdr != 0 ||
        safe.hdrContrast != 115 || safe.hdrSaturation != 110 || safe.hdrHighlights != 100)
        return 38;
    graphics::Options display;
    display.renderScale = 150;
    display.hdr = 2;
    display.nativeHud = false;
    if (!graphics::LaunchOptions(display, "JustCause2.exe", 0, 0).empty())
        return 39;
    wchar_t folder[MAX_PATH]{}, ini[MAX_PATH]{};
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"jgo", 0, ini);
    WritePrivateProfileStringW(L"General", L"RenderScale", L"75", ini);
    WritePrivateProfileStringW(L"General", L"HudResolution", L"1", ini);
    WritePrivateProfileStringW(L"General", L"Hdr", L"1", ini);
    WritePrivateProfileStringW(L"General", L"HdrPaperWhite", L"250", ini);
    WritePrivateProfileStringW(L"General", L"HdrPeak", L"1000", ini);
    WritePrivateProfileStringW(L"General", L"HdrContrast", L"130", ini);
    WritePrivateProfileStringW(L"General", L"HdrSaturation", L"0", ini);
    WritePrivateProfileStringW(L"General", L"HdrHighlights", L"150", ini);
    const auto read = ReadOptions(ini);
    DeleteFileW(ini);
    const auto defaults = ReadOptions(ini);
    if (read.renderScale != 75 || read.nativeHud || read.hdr != 1 || read.hdrPaperWhite != 250 || read.hdrPeak != 1000 ||
        read.hdrContrast != 130 || read.hdrSaturation != 0 || read.hdrHighlights != 150 ||
        defaults.renderScale != 100 || !defaults.nativeHud || defaults.hdr || defaults.hdrPaperWhite != 0 ||
        defaults.hdrPeak || defaults.hdrContrast != 115 || defaults.hdrSaturation != 110 || defaults.hdrHighlights != 100)
        return 40;
    return 0;
}

// The filters draw into a game-sized texture that is not a swap chain buffer, as with Render Scale on.
int SceneTextureOnWarp()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D10Device> device;
    if (FAILED(D3D10CreateDevice(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &device)))
        return 41;
    D3D10_TEXTURE2D_DESC desc{};
    desc.Width = 48;
    desc.Height = 27;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE;
    std::vector<std::uint32_t> pixels(48 * 27);
    for (int i = 0; i < 48 * 27; ++i)
        pixels[i] = (i % 48) < 24 ? 0xff000000u : 0xffffffffu;
    const D3D10_SUBRESOURCE_DATA data{pixels.data(), 48 * 4, 0};
    ComPtr<ID3D10Texture2D> scene;
    if (FAILED(device->CreateTexture2D(&desc, &data, &scene)))
        return 41;
    using namespace graphics::scene;
    delete resources;
    resources = nullptr;
    graphics::scene::filters = {2, 0.5f};
    frames = 0;
    if (!Draw(device.Get(), scene.Get(), nullptr) || failed || frames != 1)
        return 42;
    D3D10_TEXTURE2D_DESC staging = desc;
    staging.Usage = D3D10_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ComPtr<ID3D10Texture2D> readback;
    D3D10_MAPPED_TEXTURE2D mapped{};
    if (FAILED(device->CreateTexture2D(&staging, nullptr, &readback)))
        return 41;
    device->CopyResource(readback.Get(), scene.Get());
    if (FAILED(readback->Map(0, D3D10_MAP_READ, 0, &mapped)))
        return 41;
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + 13 * mapped.RowPitch;
    const bool kept = row[4 * 4] < 8 && row[44 * 4] > 247;
    readback->Unmap(0);
    delete resources;
    resources = nullptr;
    return kept ? 0 : 43;
}

/// <summary>Draws the single-sample linear depth pass with the game's depth copy still bound when its shader is set,
/// then draws shadow casters into a three-cascade atlas over two frames. The scene depth must be the target bound at
/// the draw, and one caster dropped from the far cascade must count as one changed draw.</summary>
int DepthAndShadowCastersOnWarp()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D10Device1> device;
    if (FAILED(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_FEATURE_LEVEL_10_0,
            D3D10_1_SDK_VERSION, &device)))
        return 110;
    const char source[] = R"(
float4 FullMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0);
}
float SingleDepthMain(float4 position : SV_Position) : SV_Target { return 7.0; }
)";
    ComPtr<ID3DBlob> fullCode, depthCode;
    if (FAILED(D3DCompile(source, sizeof(source) - 1, "DepthTest", nullptr, nullptr, "FullMain", "vs_4_0", 0, 0, &fullCode,
            nullptr)) ||
        FAILED(D3DCompile(source, sizeof(source) - 1, "DepthTest", nullptr, nullptr, "SingleDepthMain", "ps_4_0", 0, 0,
            &depthCode, nullptr)))
        return 111;
    std::memcpy(graphics::shaders::linearDepthSingleShader.bytes, static_cast<BYTE*>(depthCode->GetBufferPointer()) + 4, 16);
    graphics::ShaderOptions options{};
    options.sceneDepth = true;
    options.diagnostics = true;
    if (!graphics::InstallShaderSwaps(device.Get(), options, nullptr, [](const char* line) { std::printf("  %s\n", line); }))
        return 112;
    ComPtr<ID3D10VertexShader> full;
    ComPtr<ID3D10PixelShader> depth;
    device->CreateVertexShader(fullCode->GetBufferPointer(), fullCode->GetBufferSize(), &full);
    device->CreatePixelShader(depthCode->GetBufferPointer(), depthCode->GetBufferSize(), &depth);
    if (!full || !depth || depth.Get() != graphics::shaders::depthSinglePs)
        return 113;

    const auto target = [&](ComPtr<ID3D10Texture2D>& texture, ComPtr<ID3D10RenderTargetView>& view) {
        D3D10_TEXTURE2D_DESC desc{16, 16, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
            D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE, 0, 0};
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)) &&
            SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &view));
    };
    ComPtr<ID3D10Texture2D> copyTexture, linearTexture;
    ComPtr<ID3D10RenderTargetView> copyTarget, linearTarget;
    if (!target(copyTexture, copyTarget) || !target(linearTexture, linearTarget))
        return 114;
    const D3D10_VIEWPORT screen{0, 0, 16, 16, 0.0f, 1.0f};
    device->RSSetViewports(1, &screen);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(full.Get());
    ID3D10RenderTargetView* view = copyTarget.Get();
    device->OMSetRenderTargets(1, &view, nullptr);
    device->PSSetShader(depth.Get());
    view = linearTarget.Get();
    device->OMSetRenderTargets(1, &view, nullptr);
    device->Draw(3, 0);
    ComPtr<ID3D10Resource> captured;
    if (graphics::SceneDepth())
        graphics::SceneDepth()->GetResource(&captured);
    if (captured.Get() != linearTexture.Get())
        return 115;

    // A 16x48 shadow atlas: cascade n draws into rows 16n to 16n + 15.
    const D3D10_TEXTURE2D_DESC atlasDesc{16, 48, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D10_USAGE_DEFAULT,
        D3D10_BIND_DEPTH_STENCIL, 0, 0};
    ComPtr<ID3D10Texture2D> atlas;
    ComPtr<ID3D10DepthStencilView> atlasView;
    const std::uint16_t indexData[6]{0, 1, 2, 0, 2, 1};
    const D3D10_BUFFER_DESC indexDesc{sizeof(indexData), D3D10_USAGE_DEFAULT, D3D10_BIND_INDEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA indexInit{indexData, 0, 0};
    ComPtr<ID3D10Buffer> indices;
    if (FAILED(device->CreateTexture2D(&atlasDesc, nullptr, &atlas)) ||
        FAILED(device->CreateDepthStencilView(atlas.Get(), nullptr, &atlasView)) ||
        FAILED(device->CreateBuffer(&indexDesc, &indexInit, &indices)))
        return 116;
    device->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
    device->PSSetShader(nullptr);
    auto& casters = graphics::shaders::shadowCasters;
    const auto frame = [&](bool dropFar) {
        graphics::BeginShadowCasterFrame();
        device->OMSetRenderTargets(0, nullptr, atlasView.Get());
        for (UINT cascade = 0; cascade < 3; ++cascade)
        {
            const D3D10_VIEWPORT slice{0, static_cast<INT>(cascade * 16), 16, 16, 0.0f, 1.0f};
            device->RSSetViewports(1, &slice);
            device->DrawIndexed(3, 0, 0);
            if (!(dropFar && cascade == 2))
                device->DrawIndexed(3, 3, 0);
        }
        view = linearTarget.Get();
        device->OMSetRenderTargets(1, &view, nullptr);
        device->DrawIndexed(3, 0, 0);
        graphics::CountShadowCasterFrame(true);
    };
    frame(false);
    frame(true);
    std::printf("  Shadow casters: draws %llu/%llu/%llu, still changes %llu/%llu/%llu.\n", casters.draws[0],
        casters.draws[1], casters.draws[2], casters.stillChanges[0], casters.stillChanges[1], casters.stillChanges[2]);
    if (casters.draws[0] != 4 || casters.draws[1] != 4 || casters.draws[2] != 3 || casters.stillChanges[0] ||
        casters.stillChanges[1] || casters.stillChanges[2] != 1 || casters.stillChangedFrames[2] != 1)
        return 117;
    if (graphics::ShadowMapResolution() != 16)
        return 118;
    if (graphics::shaders::indexedCpu.calls != 13 || graphics::shaders::drawCpu.calls != 1 ||
        graphics::shaders::casterRecordCpu.calls != 11 || graphics::shaders::casterCompareCpu.calls != 2)
        return 122;
    device->OMSetRenderTargets(0, nullptr, atlasView.Get());
    device->RSSetViewports(1, &screen);
    device->DrawIndexed(3, 0, 0);
    if (!casters.current[0].empty())
        return 126;
    for (int skippedHud = 0; skippedHud < 16; ++skippedHud)
    {
        graphics::BeginShadowCasterFrame();
        device->DrawIndexed(3, 0, 0);
        if (casters.current[0].size() != 1)
            return 125;
    }
    const auto indexed = graphics::shaders::indexedCpu.calls;
    graphics::shaders::diagnosticLogging = false;
    frame(false);
    if (graphics::shaders::indexedCpu.calls != indexed || casters.draws[0] != 4 || graphics::ShadowMapResolution() != 16)
        return 123;
    using namespace graphics::scene;
    // The game multiply reads the snap translation; the wrapper must keep the original intact.
    multiplyShadowMatrix = [](const float*, const float* snap, float* result) { std::memcpy(result, snap, 16 * sizeof(float)); };
    const float matrix[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1f, 0.2f, 0, 1};
    float result[16]{};
    temporalResolving = false;
    jitterIndex = 1;
    JitteredShadowProjection(matrix, matrix, result);
    if (std::memcmp(result, matrix, sizeof(result)))
        return 119;
    temporalResolving = true;
    for (unsigned phase = 1; phase <= 8; ++phase)
    {
        jitterIndex = phase;
        JitteredShadowProjection(matrix, matrix, result);
        const float x = std::fabs(result[12] - matrix[12]), y = std::fabs(result[13] - matrix[13]);
        if (!(x <= 1.0f / 16.0f && y <= 1.0f / 16.0f && y > 0) ||
            std::memcmp(result, matrix, 12 * sizeof(float)) || result[14] != matrix[14] || result[15] != matrix[15])
            return 121;
    }
    temporalResolving = false;
    jitterIndex = 0;
    return 0;
}

float lastLodDistance{};

bool __fastcall RecordLodSelect(void*, void*, BYTE*, DWORD, DWORD, DWORD, const float*, float distanceSquared, DWORD)
{
    lastLodDistance = distanceSquared;
    return true;
}

/// <summary>At LOD Distance 200%, small props select at Ultra range, large models at the full range, and sizes in
/// between and models without a box in the right order.</summary>
int SizedLodSelection()
{
    const float limits[] = {0, 100, 625, 2500, 10000, 250000};
    const DWORD distanceCull = 2 | (1 << 26);
    if (ClassifyLodCull(distanceCull, 0.5f, 200.0f, 201.0f, limits) != LodCullState::Crossed ||
        ClassifyLodCull(distanceCull, 0.5f, 150.0f, 200.0f, limits) != LodCullState::Within ||
        ClassifyLodCull(distanceCull, 0.5f, 201.0f, 300.0f, limits) != LodCullState::AlreadyOutside ||
        ClassifyLodCull(1 << 26, 0.5f, 200.0f, 300.0f, limits) != LodCullState::Ineligible ||
        ClassifyLodCull(2 | (6 << 26), 0.5f, 200.0f, 300.0f, limits) != LodCullState::Ineligible)
        return 124;
    lodScale = 6.0f;
    lodSelect = reinterpret_cast<LodSelectFn>(&RecordLodSelect);
    const auto select = [](float halfSize, bool hasModel) {
        const float model[7]{0.0f, -halfSize, -halfSize, -halfSize, halfSize, halfSize, halfSize};
        BYTE state[0xCC]{};
        const float* pointer = hasModel ? model : nullptr;
        std::memcpy(state + 0xC4, &pointer, sizeof(pointer));
        SizedLodSelect(nullptr, nullptr, state, 0, 0, 0, nullptr, 100.0f, 0);
        return lastLodDistance;
    };
    const float prop = select(0.5f, true), middle = select(2.7f, true), large = select(20.0f, true),
                none = select(0.0f, false);
    std::printf("  Sized LOD: squared distance 100 selects as %.1f prop, %.1f middle, %.1f large, %.1f without a model.\n",
        prop, middle, large, none);
    lodScale = kUltraScale;
    if (std::fabs(prop - 400.0f) > 0.01f || std::fabs(large - 100.0f) > 0.01f || std::fabs(none - 100.0f) > 0.01f)
        return 120;
    return middle > 100.0f && middle < 400.0f ? 0 : 121;
}

int main(int argc, char** argv)
{
    using namespace graphics;
    gpu::timer.nextLog = gpu::kLogInterval;
    for (unsigned interval = 1; interval <= 120; ++interval)
    {
        gpu::timer.cpuFrames.assign(3600, 8.0);
        gpu::timer.cpuSum = 28800.0;
        gpu::FinishInterval(interval * gpu::kLogInterval, nullptr);
        if (!gpu::timer.cpuFrames.empty() || gpu::timer.cpuSum != 0.0 ||
            gpu::timer.nextLog != (interval + 1) * gpu::kLogInterval)
            return 127;
    }
    gpu::timer = {};
    const char* stock = "\"E:\\Games\\Just Cause 2\\JustCause2.exe\" ";
    if (!LaunchOptions(Options{}, stock, 1920, 1080).empty())
        return 3;

    Options options;
    options.window = WindowMode::Borderless;
    options.frameLimit = 60;
    options.vsync = 0;
    options.fieldOfView = 120;
    options.frameLatency = 1;
    options.filmGrain = 0;
    options.shadowDistance = 150;
    if (LaunchOptions(options, stock, 2560, 1440) !=
        "/windowed/borderless/widthW=2560/heightW=1440/frameratecap=60/vsync=0/fovfactor=1.20/dxframelatency=1/filmgrain=0/shadowcull=1.50")
        return 4;

    // Options already on the command line stay with the user.
    std::string skipped;
    if (LaunchOptions(options, "JustCause2.exe /FrameRateCap=30 /windowed", 2560, 1440, &skipped) !=
        "/borderless/widthW=2560/heightW=1440/vsync=0/fovfactor=1.20/dxframelatency=1/filmgrain=0/shadowcull=1.50" ||
        skipped != "windowed frameratecap")
        return 5;
    if (HasOption("/vsyncx=1", "vsync") || !HasOption("/vsync:1", "vsync") || HasOption("vsync", "vsync"))
        return 6;

    Options wild;
    wild.window = static_cast<WindowMode>(9);
    wild.frameLimit = -5;
    wild.vsync = 7;
    wild.fieldOfView = 1000;
    wild.frameLatency = 9;
    wild.adapter = 99;
    const auto safe = Sanitized(wild);
    if (safe.window != WindowMode::Game || safe.frameLimit || safe.vsync != kGameSetting || safe.fieldOfView != 100 ||
        safe.frameLatency || safe.adapter != kGameSetting)
        return 7;

    options = {};
    options.window = WindowMode::Borderless;
    if (LaunchOptions(options, stock, 0, 0) != "/windowed/borderless")
        return 8;

    options = {};
    options.geometricDetail = 3;
    wild = {};
    wild.geometricDetail = 7;
    if (LaunchOptions(options, stock, 0, 0) != "/lodfactor=3" || Sanitized(wild).geometricDetail != kGameSetting)
        return 8;
    // LOD Distance past 100% needs the Ultra branch it scales.
    wild = {};
    wild.geometricDetail = 1;
    wild.lodDistance = 200;
    if (Sanitized(wild).geometricDetail != 3 || Sanitized(wild).lodDistance != 200)
        return 29;
    wild.lodDistance = 400;
    if (Sanitized(wild).geometricDetail != 1 || Sanitized(wild).lodDistance != 100)
        return 29;

    options = {};
    options.anisotropy = 6;
    options.mipBias = 50;
    if (LaunchOptions(options, stock, 0, 0) != "/aniso=6")
        return 9;
    wild = {};
    wild.anisotropy = 7;
    wild.mipBias = 500;
    if (Sanitized(wild).anisotropy != kGameSetting || Sanitized(wild).mipBias)
        return 10;

    D3D10_SAMPLER_DESC sampler{};
    sampler.Filter = D3D10_FILTER_ANISOTROPIC;
    sampler.MaxAnisotropy = 16;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    if (Biased(sampler, 0.5f).MipLODBias != 0.5f || Biased(sampler, 0.0f).MipLODBias != 0.0f)
        return 11;
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.MipLODBias = 15.5f;
    if (Biased(sampler, 1.0f).MipLODBias != 15.99f)
        return 12;
    sampler.MipLODBias = 0.0f;
    // Shadow comparison, point minification and single-mip samplers keep their bias.
    sampler.Filter = D3D10_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    if (Biased(sampler, 1.0f).MipLODBias != 0.0f)
        return 13;
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
    if (Biased(sampler, 1.0f).MipLODBias != 0.0f)
        return 14;
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.MaxLOD = 0.0f;
    if (Biased(sampler, 1.0f).MipLODBias != 0.0f)
        return 15;

    options = {};
    options.ambientOcclusion = 1;
    options.shadowResolution = 2;
    options.pointLightSpecular = 0;
    options.postEffects = 0;
    options.swapChainBuffers = 2;
    options.sharpening = 50;
    if (LaunchOptions(options, stock, 0, 0) != "/ssao=1/shadowres=1/plspec=0/posteffects=0/dxbuffers=2")
        return 16;
    wild = {};
    wild.swapChainBuffers = 4;
    wild.sharpening = 101;
    wild.ambientOcclusion = 3;
    if (Sanitized(wild).swapChainBuffers || Sanitized(wild).sharpening || Sanitized(wild).ambientOcclusion != kGameSetting)
        return 17;

    // The game raises each filter's blend factor to /inputsmoothing, so 0 turns smoothing off and 100% is stock.
    options = {};
    options.inputSmoothing = 0;
    if (LaunchOptions(options, stock, 0, 0) != "/inputsmoothing=0.00")
        return 18;
    options.inputSmoothing = 150;
    if (LaunchOptions(options, stock, 0, 0) != "/inputsmoothing=1.50" ||
        !LaunchOptions(options, "JustCause2.exe /inputsmoothing=2", 0, 0).empty())
        return 19;
    wild = {};
    wild.inputSmoothing = -25;
    if (Sanitized(wild).inputSmoothing != 100)
        return 25;
    wild = {};
    wild.distantLights = 3;
    wild.farTraffic = 2;
    wild.terrainDetail = 2;
    wild.terrainDistance = 2;
    if (Sanitized(wild).distantLights || Sanitized(wild).farTraffic || Sanitized(wild).terrainDetail ||
        Sanitized(wild).terrainDistance)
        return 28;
    if (const int result = SharpenOnWarp())
        return result;
    if (const int result = FxaaOnWarp(1))
        return result;
    if (const int result = FxaaOnWarp(2))
        return result;
    if (const int result = SmaaOnWarp())
        return result;
    if (const int result = AtmosphereMaths())
        return result;
    if (const int result = DisplayOptions())
        return result;
    if (const int result = SoftGlowOnWarp())
        return result;
    if (const int result = WaterBindOnWarp())
        return result;
    if (const int result = DepthAndShadowCastersOnWarp())
        return result;
    if (const int result = SizedLodSelection())
        return result;
    if (const int result = SceneTextureOnWarp())
        return result;
    if (const int result = CloudCoverageOnWarp(argc > 1 ? argv[1] : nullptr))
        return result;
    if (const int result = HorizonOnWarp(argc > 1 ? argv[1] : nullptr))
        return result;
    if (const int result = BounceOnWarp(argc > 1 ? argv[1] : nullptr))
        return result;
    if (const int result = WakeTrail())
        return result;
    // Every swap compiles with all options on, in the startup job, and the job signals the device hook.
    {
        using namespace graphics::shaders;
        queuedOptions = {0.5f, 2, 2, true, true, true, 1, 1};
        queuedDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!CompileJob() || WaitForSingleObject(queuedDone, 0) != WAIT_OBJECT_0)
            return 54;
        CloseHandle(queuedDone);
        queuedDone = nullptr;
    }
    // The scene filter job leaves every filter shader in the cache, so the game's device compiles none of them again.
    {
        using namespace graphics::scene;
        compilingFilters = true;
        if (!CompileFilters() || compilingFilters || compiledShaders.empty())
            return 55;
        const auto cached = compiledShaders.size();
        if (!CompileFilters() || compiledShaders.size() != cached)
            return 56;
        std::printf("  Loading jobs: shader swaps compiled, %zu scene filter shaders cached.\n", cached);
    }
    return AtmosphereOnWarp(argc > 1 ? argv[1] : nullptr);
}
