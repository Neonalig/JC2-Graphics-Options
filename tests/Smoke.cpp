#include "../src/Plugin.cpp"

int main()
{
    IMAGE_NT_HEADERS32 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt.FileHeader.TimeDateStamp = 0x4C1B5791;
    nt.OptionalHeader.SizeOfImage = 0x10D2000;
    if (!Supported(nt) || !Enabled(L".\\missing.ini"))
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
    return 0;
}
