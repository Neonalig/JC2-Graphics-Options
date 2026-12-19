#include <Windows.h>
#include "JC2Display.h"
#include "JC2Imports.h"
#include "JC2Logging.h"
#include "JC2Settings.h"
#include "Device.h"
#include "Options.h"
#include "Scene.h"
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>

namespace
{

using CommandLineFn = LPSTR(WINAPI*)();
CommandLineFn originalCommandLine;
std::string suffix;
std::string combined;
std::string lastSource;
std::atomic<unsigned> calls{};
wchar_t logPath[MAX_PATH]{};

void Log(const char* message)
{
    jc2::logging::Write(logPath, message);
}

bool Supported(const IMAGE_NT_HEADERS32& nt)
{
    return nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
        nt.FileHeader.TimeDateStamp == 0x4C1B5791 && nt.OptionalHeader.SizeOfImage == 0x10D2000;
}

int Setting(const wchar_t* ini, const wchar_t* key, int fallback)
{
    wchar_t text[32]{};
    GetPrivateProfileStringW(L"General", key, L"", text, static_cast<DWORD>(std::size(text)), ini);
    wchar_t* end{};
    const long value = std::wcstol(text, &end, 10);
    return end != text && *end == L'\0' ? static_cast<int>(value) : fallback;
}

graphics::Options ReadOptions(const wchar_t* ini)
{
    graphics::Options options;
    options.window = static_cast<graphics::WindowMode>(Setting(ini, L"WindowMode", 0));
    options.frameLimit = Setting(ini, L"FrameLimit", options.frameLimit);
    options.vsync = Setting(ini, L"VSync", options.vsync);
    options.refreshRate = Setting(ini, L"RefreshRate", options.refreshRate);
    options.fieldOfView = Setting(ini, L"FieldOfView", options.fieldOfView);
    options.inputSmoothing = Setting(ini, L"InputSmoothing", options.inputSmoothing);
    options.frameLatency = Setting(ini, L"FrameLatency", options.frameLatency);
    options.filmGrain = Setting(ini, L"FilmGrain", options.filmGrain);
    options.edgeFade = Setting(ini, L"EdgeFade", options.edgeFade);
    options.shadowDistance = Setting(ini, L"ShadowDistance", options.shadowDistance);
    options.hbao = Setting(ini, L"HBAO", options.hbao);
    options.adapter = Setting(ini, L"Adapter", options.adapter);
    options.anisotropy = Setting(ini, L"Anisotropy", options.anisotropy);
    options.ambientOcclusion = Setting(ini, L"AmbientOcclusion", options.ambientOcclusion);
    options.shadowResolution = Setting(ini, L"ShadowResolution", options.shadowResolution);
    options.pointLightSpecular = Setting(ini, L"PointLightSpecular", options.pointLightSpecular);
    options.postEffects = Setting(ini, L"PostEffects", options.postEffects);
    options.swapChainBuffers = Setting(ini, L"SwapChainBuffers", options.swapChainBuffers);
    options.mipBias = Setting(ini, L"MipBias", options.mipBias);
    options.sharpening = Setting(ini, L"Sharpening", options.sharpening);
    options.antiAliasing = Setting(ini, L"AntiAliasing", options.antiAliasing);
    options.fog = Setting(ini, L"HeightFog", options.fog);
    options.sunShafts = Setting(ini, L"SunShafts", options.sunShafts);
    options.clouds = Setting(ini, L"VolumetricClouds", options.clouds);
    options.renderScale = Setting(ini, L"RenderScale", options.renderScale);
    options.nativeHud = Setting(ini, L"HudResolution", 0) == 0;
    options.hdr = Setting(ini, L"Hdr", 0) == 1;
    options.hdrPaperWhite = Setting(ini, L"HdrPaperWhite", options.hdrPaperWhite);
    options.hdrPeak = Setting(ini, L"HdrPeak", options.hdrPeak);
    return graphics::Sanitized(options);
}

// The game copies the returned string immediately, so one rebuilt buffer serves every call.
LPSTR WINAPI CommandLine()
{
    const LPSTR source = originalCommandLine();
    if (!source || suffix.empty())
        return source;
    if (lastSource != source || combined.empty())
    {
        lastSource = source;
        combined = source;
        while (!combined.empty() && (combined.back() == ' ' || combined.back() == '\t'))
            combined.pop_back();
        combined += suffix;
    }
    if (calls.fetch_add(1) == 0 && *logPath)
    {
        const std::string line = "The game read its command line: " + combined;
        Log(line.c_str());
    }
    return combined.data();
}

bool InstallHook()
{
    // Another plugin may already wrap the import. Chain to whatever the slot holds.
    return jc2::HookImport(nullptr, "kernel32.dll", "GetCommandLineA", reinterpret_cast<void*>(&CommandLine),
        reinterpret_cast<void**>(&originalCommandLine));
}

void DesktopSize(int& width, int& height)
{
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    width = height = 0;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode))
    {
        width = static_cast<int>(mode.dmPelsWidth);
        height = static_cast<int>(mode.dmPelsHeight);
    }
}
}

extern "C" __declspec(dllexport) void __cdecl InitializeASI()
{
    static LONG initialized{};
    if (InterlockedExchange(&initialized, 1))
        return;
    wchar_t exe[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return;
    const auto root = std::filesystem::path(exe).parent_path();
    const auto ini = jc2::SettingsFile(root, "jc2.graphics-options");
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const bool supported = dos && dos->e_magic == IMAGE_DOS_SIGNATURE &&
        Supported(*reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + dos->e_lfanew));
    if (jc2::logging::Enabled(ini.c_str(), L"General"))
    {
        const auto log = root / L"JC2GraphicsOptions.log";
        wcscpy_s(logPath, log.c_str());
        DeleteFileW(log.c_str());
        Log(supported ? "Graphics Options " MOD_VERSION " loaded." : "Graphics Options " MOD_VERSION " unsupported executable.");
    }
    if (!supported)
        return;

    const auto options = ReadOptions(ini.c_str());
    jc2::DisplayOptionsV1 display{};
    display.renderScale = static_cast<unsigned>(options.renderScale);
    display.nativeHud = options.nativeHud;
    display.hdr = options.hdr;
    display.paperWhite = static_cast<float>(options.hdrPaperWhite);
    display.peakBrightness = static_cast<float>(options.hdrPeak);
    display.log = &Log;
    if (!jc2::ConfigureDisplay(display))
        Log("Could not set the display output. Render Scale and HDR need Asset Composition 0.15.0 or later.");
    const int roadMips = Setting(ini.c_str(), L"RoadMips", 0);
    if (roadMips > 0)
        Log(roadMips == 1 ? "Road Texture Mips: Complete. Asset Composition publishes the road textures."
                          : "Road Texture Mips: Fade Detail. Asset Composition publishes the road textures.");
    if (options.mipBias > 0)
    {
        char line[64];
        sprintf_s(line, "Texture mip bias +%.2f.", options.mipBias / 100.0);
        Log(line);
        if (!graphics::WatchDevice(image, options.mipBias / 100.0f, nullptr, &Log))
            Log("Could not watch device creation. Mip bias is off.");
    }
    const graphics::SceneFilters filters{options.antiAliasing, options.sharpening / 100.0f, options.fog, options.sunShafts,
        options.clouds};
    if (filters.antiAliasing > 0 || filters.sharpening > 0.0f || filters.Atmosphere())
    {
        char line[160];
        sprintf_s(line, "Scene filters: anti-aliasing %d, sharpening %d%%, height fog %d, sun shafts %d, clouds %d.",
            options.antiAliasing, options.sharpening, options.fog, options.sunShafts, options.clouds);
        Log(line);
        if (!graphics::InstallSceneFilters(image, filters, &Log))
            Log("Could not hook the HUD pass. Scene filters are off.");
    }
    int width{}, height{};
    DesktopSize(width, height);
    const LPSTR current = GetCommandLineA();
    std::string skipped;
    suffix = graphics::LaunchOptions(options, current ? current : "", width, height, &skipped);
    if (*logPath)
    {
        char line[160];
        sprintf_s(line, "Primary display %dx%d.", width, height);
        Log(line);
        if (!skipped.empty())
            Log(("Kept the game's existing launch options: " + skipped).c_str());
        Log(suffix.empty() ? "Every option uses the game setting." : ("Adding launch options: " + suffix).c_str());
    }
    if (suffix.empty())
        return;
    if (!InstallHook())
    {
        suffix.clear();
        Log("Could not hook the command line. The game keeps its own settings.");
        return;
    }
    Log("Hooked the command line. Waiting for the game to read it.");
}
