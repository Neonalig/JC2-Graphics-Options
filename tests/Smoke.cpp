#include "../src/Plugin.cpp"
#include "../src/Device.cpp"
#include "../src/Sharpen.cpp"
#include <vector>

// Runs the sharpening pass on a WARP swap chain holding a grey step and checks the edge gains contrast.
int SharpenOnWarp()
{
    using Microsoft::WRL::ComPtr;
    const HWND window = CreateWindowExW(0, L"STATIC", L"Smoke", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc = {64, 64, {60, 1}, DXGI_FORMAT_R8G8B8A8_UNORM};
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
    std::vector<std::uint32_t> pixels(64 * 64);
    for (int i = 0; i < 64 * 64; ++i)
        pixels[i] = (i % 64) < 32 ? 0xFF404040u : 0xFFC0C0C0u;
    device->UpdateSubresource(back.Get(), 0, nullptr, pixels.data(), 64 * 4, 0);

    graphics::sharpen::strength = 1.0f;
    graphics::sharpen::DrawFrame(chain.Get());
    if (graphics::sharpen::failed || !graphics::sharpen::frames)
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
    const auto* row = reinterpret_cast<const std::uint8_t*>(mapped.pData) + 32 * mapped.RowPitch;
    const int flatDark = row[4 * 8], darkEdge = row[4 * 31], brightEdge = row[4 * 32], flatBright = row[4 * 50];
    readback->Unmap(0);
    DestroyWindow(window);
    // Flat areas keep their value, the edge pixels move apart.
    if (flatDark != 0x40 || flatBright != 0xC0 || darkEdge >= 0x40 || brightEdge <= 0xC0)
        return 24;
    return 0;
}

int main()
{
    IMAGE_NT_HEADERS32 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt.FileHeader.TimeDateStamp = 0x4C1B5791;
    nt.OptionalHeader.SizeOfImage = 0x10D2000;
    if (!Supported(nt))
        return 1;
    ++nt.FileHeader.TimeDateStamp;
    if (Supported(nt))
        return 2;

    using namespace graphics;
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
    options.shadowResolution = 1;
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
    return SharpenOnWarp();
}
